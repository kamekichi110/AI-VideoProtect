// AI-VideoProtect - subprocess implementation (Win32 / POSIX).
#include "process.hpp"

#include <algorithm>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <limits.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace aivp {

struct Process::Impl {
#ifdef _WIN32
  HANDLE process = nullptr;
  HANDLE stdinWrite = nullptr;
  HANDLE stdoutRead = nullptr;
  HANDLE stderrRead = nullptr;
#else
  pid_t pid = -1;
  int stdinFd = -1;
  int stdoutFd = -1;
  int stderrFd = -1;
#endif
  std::thread stderrThread;
  mutable std::mutex stderrMu;
  std::string stderrText;
  bool waited = false;
  int exitCode = -1;

  void DrainStderr() {
    char buf[4096];
    for (;;) {
#ifdef _WIN32
      DWORD n = 0;
      if (!ReadFile(stderrRead, buf, sizeof(buf), &n, nullptr) || n == 0) break;
#else
      ssize_t n = ::read(stderrFd, buf, sizeof(buf));
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
#endif
      std::lock_guard<std::mutex> lock(stderrMu);
      // Keep only the tail; ffmpeg error output can be long.
      stderrText.append(buf, static_cast<size_t>(n));
      if (stderrText.size() > 65536)
        stderrText.erase(0, stderrText.size() - 65536);
    }
  }
};

Process::Process() : impl_(std::make_unique<Impl>()) {}

Process::~Process() {
  Terminate();
  Wait();
}

bool Process::running() const {
#ifdef _WIN32
  return impl_->process != nullptr && !impl_->waited;
#else
  return impl_->pid > 0 && !impl_->waited;
#endif
}

std::string Process::StderrText() const {
  std::lock_guard<std::mutex> lock(impl_->stderrMu);
  return impl_->stderrText;
}

#ifdef _WIN32
namespace {

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                              static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      out.data(), n);
  return out;
}

std::string WideToUtf8(const std::wstring& s) {
  if (s.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, s.data(),
                              static_cast<int>(s.size()), nullptr, 0,
                              nullptr, nullptr);
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      out.data(), n, nullptr, nullptr);
  return out;
}

// Standard Windows command-line quoting (CommandLineToArgvW inverse).
std::wstring QuoteArg(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos)
    return arg;
  std::wstring out = L"\"";
  size_t backslashes = 0;
  for (wchar_t ch : arg) {
    if (ch == L'\\') {
      ++backslashes;
      continue;
    }
    if (ch == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(ch);
    }
    backslashes = 0;
  }
  out.append(backslashes * 2, L'\\');
  out.push_back(L'"');
  return out;
}

}  // namespace

bool Process::Start(const std::vector<std::string>& args, bool stdinPipe,
                    bool stdoutPipe, std::string& error) {
  if (args.empty()) {
    error = "empty command";
    return false;
  }
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE inRead = nullptr, inWrite = nullptr;
  HANDLE outRead = nullptr, outWrite = nullptr;
  HANDLE errRead = nullptr, errWrite = nullptr;
  auto makePipe = [&](HANDLE& readEnd, HANDLE& writeEnd, bool parentWrites) {
    if (!CreatePipe(&readEnd, &writeEnd, &sa, 0)) return false;
    // The parent's end must not be inherited by the child.
    SetHandleInformation(parentWrites ? writeEnd : readEnd,
                         HANDLE_FLAG_INHERIT, 0);
    return true;
  };
  bool ok = makePipe(errRead, errWrite, /*parentWrites=*/false);
  if (ok && stdinPipe) ok = makePipe(inRead, inWrite, /*parentWrites=*/true);
  if (ok && stdoutPipe) ok = makePipe(outRead, outWrite, /*parentWrites=*/false);
  if (!ok) {
    error = "CreatePipe failed";
    for (HANDLE h : {inRead, inWrite, outRead, outWrite, errRead, errWrite})
      if (h) CloseHandle(h);
    return false;
  }

  // NUL device for any standard stream we do not pipe, so a GUI-subsystem
  // parent without a console still gives the child valid handles.
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, nullptr);

  std::wstring cmdline;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i) cmdline.push_back(L' ');
    cmdline += QuoteArg(Utf8ToWide(args[i]));
  }
  std::vector<wchar_t> cmdBuf(cmdline.begin(), cmdline.end());
  cmdBuf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = stdinPipe ? inRead : nul;
  si.hStdOutput = stdoutPipe ? outWrite : nul;
  si.hStdError = errWrite;
  PROCESS_INFORMATION pi{};
  BOOL created = CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr,
                                TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                                &si, &pi);
  DWORD lastError = GetLastError();
  // Child ends are duplicated into the child; close ours.
  if (inRead) CloseHandle(inRead);
  if (outWrite) CloseHandle(outWrite);
  CloseHandle(errWrite);
  if (nul) CloseHandle(nul);
  if (!created) {
    if (inWrite) CloseHandle(inWrite);
    if (outRead) CloseHandle(outRead);
    CloseHandle(errRead);
    error = "CreateProcess failed for " + args[0] + " (error " +
            std::to_string(lastError) + ")";
    return false;
  }
  CloseHandle(pi.hThread);
  impl_->process = pi.hProcess;
  impl_->stdinWrite = inWrite;
  impl_->stdoutRead = outRead;
  impl_->stderrRead = errRead;
  impl_->stderrThread = std::thread([this] { impl_->DrainStderr(); });
  return true;
}

bool Process::WriteAll(const uint8_t* data, size_t size) {
  if (!impl_->stdinWrite) return false;
  size_t done = 0;
  while (done < size) {
    DWORD chunk = static_cast<DWORD>(
        std::min<size_t>(size - done, 1u << 20));
    DWORD written = 0;
    if (!WriteFile(impl_->stdinWrite, data + done, chunk, &written, nullptr) ||
        written == 0)
      return false;
    done += written;
  }
  return true;
}

void Process::CloseStdin() {
  if (impl_->stdinWrite) {
    CloseHandle(impl_->stdinWrite);
    impl_->stdinWrite = nullptr;
  }
}

size_t Process::ReadSome(uint8_t* data, size_t size) {
  if (!impl_->stdoutRead) return 0;
  DWORD n = 0;
  if (!ReadFile(impl_->stdoutRead, data, static_cast<DWORD>(size), &n,
                nullptr))
    return 0;
  return n;
}

int Process::Wait() {
  if (impl_->waited) return impl_->exitCode;
  impl_->waited = true;
  CloseStdin();
  if (impl_->process) {
    WaitForSingleObject(impl_->process, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(impl_->process, &code);
    impl_->exitCode = static_cast<int>(code);
    CloseHandle(impl_->process);
    impl_->process = nullptr;
  }
  if (impl_->stderrThread.joinable()) impl_->stderrThread.join();
  if (impl_->stderrRead) {
    CloseHandle(impl_->stderrRead);
    impl_->stderrRead = nullptr;
  }
  if (impl_->stdoutRead) {
    CloseHandle(impl_->stdoutRead);
    impl_->stdoutRead = nullptr;
  }
  return impl_->exitCode;
}

void Process::Terminate() {
  if (impl_->process && !impl_->waited)
    TerminateProcess(impl_->process, 1);
}

std::string ExeDir() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return "";
  std::wstring path(buf, n);
  size_t slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return "";
  return WideToUtf8(path.substr(0, slash));
}

bool FileExists(const std::string& path) {
  DWORD attrs = GetFileAttributesW(Utf8ToWide(path).c_str());
  return attrs != INVALID_FILE_ATTRIBUTES &&
         !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

#else  // POSIX

bool Process::Start(const std::vector<std::string>& args, bool stdinPipe,
                    bool stdoutPipe, std::string& error) {
  if (args.empty()) {
    error = "empty command";
    return false;
  }
  int inPipe[2] = {-1, -1}, outPipe[2] = {-1, -1}, errPipe[2] = {-1, -1};
  auto closeAll = [&] {
    for (int* p : {inPipe, outPipe, errPipe})
      for (int i = 0; i < 2; ++i)
        if (p[i] >= 0) ::close(p[i]);
  };
  if (::pipe(errPipe) != 0 ||
      (stdinPipe && ::pipe(inPipe) != 0) ||
      (stdoutPipe && ::pipe(outPipe) != 0)) {
    error = std::string("pipe failed: ") + std::strerror(errno);
    closeAll();
    return false;
  }
  pid_t pid = ::fork();
  if (pid < 0) {
    error = std::string("fork failed: ") + std::strerror(errno);
    closeAll();
    return false;
  }
  if (pid == 0) {
    // Child: wire stdio, then exec. _exit(127) if exec fails.
    if (stdinPipe) {
      ::dup2(inPipe[0], STDIN_FILENO);
    } else {
      int nul = ::open("/dev/null", O_RDONLY);
      if (nul >= 0) ::dup2(nul, STDIN_FILENO);
    }
    if (stdoutPipe) {
      ::dup2(outPipe[1], STDOUT_FILENO);
    } else {
      int nul = ::open("/dev/null", O_WRONLY);
      if (nul >= 0) ::dup2(nul, STDOUT_FILENO);
    }
    ::dup2(errPipe[1], STDERR_FILENO);
    closeAll();
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    ::execvp(argv[0], argv.data());
    _exit(127);
  }
  // Parent.
  if (inPipe[0] >= 0) ::close(inPipe[0]);
  if (outPipe[1] >= 0) ::close(outPipe[1]);
  ::close(errPipe[1]);
  impl_->pid = pid;
  impl_->stdinFd = inPipe[1];
  impl_->stdoutFd = outPipe[0];
  impl_->stderrFd = errPipe[0];
  impl_->stderrThread = std::thread([this] { impl_->DrainStderr(); });
  return true;
}

bool Process::WriteAll(const uint8_t* data, size_t size) {
  if (impl_->stdinFd < 0) return false;
  size_t done = 0;
  while (done < size) {
    ssize_t n = ::write(impl_->stdinFd, data + done, size - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    done += static_cast<size_t>(n);
  }
  return true;
}

void Process::CloseStdin() {
  if (impl_->stdinFd >= 0) {
    ::close(impl_->stdinFd);
    impl_->stdinFd = -1;
  }
}

size_t Process::ReadSome(uint8_t* data, size_t size) {
  if (impl_->stdoutFd < 0) return 0;
  for (;;) {
    ssize_t n = ::read(impl_->stdoutFd, data, size);
    if (n < 0 && errno == EINTR) continue;
    return n > 0 ? static_cast<size_t>(n) : 0;
  }
}

int Process::Wait() {
  if (impl_->waited) return impl_->exitCode;
  impl_->waited = true;
  CloseStdin();
  if (impl_->pid > 0) {
    int status = 0;
    while (::waitpid(impl_->pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status))
      impl_->exitCode = WEXITSTATUS(status);
    else if (WIFSIGNALED(status))
      impl_->exitCode = 128 + WTERMSIG(status);
    impl_->pid = -1;
  }
  if (impl_->stderrThread.joinable()) impl_->stderrThread.join();
  if (impl_->stderrFd >= 0) {
    ::close(impl_->stderrFd);
    impl_->stderrFd = -1;
  }
  if (impl_->stdoutFd >= 0) {
    ::close(impl_->stdoutFd);
    impl_->stdoutFd = -1;
  }
  return impl_->exitCode;
}

void Process::Terminate() {
  if (impl_->pid > 0 && !impl_->waited) ::kill(impl_->pid, SIGTERM);
}

std::string ExeDir() {
  char buf[PATH_MAX];
  ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return "";
  buf[n] = '\0';
  std::string path(buf);
  size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? "" : path.substr(0, slash);
}

bool FileExists(const std::string& path) {
  return ::access(path.c_str(), F_OK) == 0;
}

#endif  // _WIN32

size_t Process::ReadExact(uint8_t* data, size_t size) {
  size_t done = 0;
  while (done < size) {
    size_t n = ReadSome(data + done, size - done);
    if (n == 0) break;
    done += n;
  }
  return done;
}

int RunCapture(const std::vector<std::string>& args, std::string& stdoutText,
               std::string& stderrText, std::string& error) {
  Process proc;
  if (!proc.Start(args, /*stdinPipe=*/false, /*stdoutPipe=*/true, error))
    return -1;
  stdoutText.clear();
  uint8_t buf[8192];
  for (;;) {
    size_t n = proc.ReadSome(buf, sizeof(buf));
    if (n == 0) break;
    stdoutText.append(reinterpret_cast<const char*>(buf), n);
  }
  int rc = proc.Wait();
  stderrText = proc.StderrText();
  return rc;
}

}  // namespace aivp
