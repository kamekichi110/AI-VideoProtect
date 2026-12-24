// AI-VideoProtect entry point.
//
//   AI-VideoProtect.exe            -> GUI (Windows)
//   aivideoprotect.exe in.mp4 out.mp4 [--strength weak|normal|strong]
//                                  -> CLI (console subsystem, waits)
//   aivideoprotect.exe --selftest  -> internal verification
//
// The GUI binary also accepts CLI arguments (attaching to the parent
// console), but a GUI-subsystem process does not block the shell, so
// scripts should use the console binary aivideoprotect.exe.
#include <cstdio>
#include <string>
#include <vector>

#include "core.hpp"
#include "ffmpeg_runner.hpp"
#include "selftest.hpp"

namespace {

void PrintUsage() {
  std::printf(
      "AI-VideoProtect - strength-based invisible AI-training obstruction\n"
      "\n"
      "usage:\n"
      "  aivideoprotect <input> <output> [--strength weak|normal|strong]\n"
      "  aivideoprotect --selftest\n"
      "  AI-VideoProtect            (GUI, Windows)\n"
      "\n"
      "  --strength   weak   (D=6,  max shift 4.5, picture quality first)\n"
      "               normal (D=8,  max shift 5.5, default)\n"
      "               strong (D=10, max shift 7.0, robustness first)\n"
      "\n"
      "output: short side capped at 720 (never upscaled), 30/60fps,\n"
      "        H.264 libx264 CRF18 yuv420p + AAC-LC 44.1kHz stereo 128kbps,\n"
      "        duration unchanged, prohibition metadata embedded.\n"
      "        Requires ffmpeg/ffprobe (bundled ffmpeg\\ folder or PATH).\n"
      "        This does not technically stop AI training; see README.\n");
}

int RunCli(const std::vector<std::string>& args) {
  std::vector<std::string> positional;
  aivp::Strength strength = aivp::Strength::Normal;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--help" || a == "-h") {
      PrintUsage();
      return 0;
    }
    if (a == "--selftest") {
      return aivp::RunSelfTest(
          [](const std::string& line) { std::printf("%s\n", line.c_str()); });
    }
    if (a == "--strength") {
      if (i + 1 >= args.size()) {
        std::fprintf(stderr, "error: --strength requires a value\n");
        return 2;
      }
      if (!aivp::ParseStrength(args[++i], strength)) {
        std::fprintf(stderr,
                     "error: --strength must be weak|normal|strong: %s\n",
                     args[i].c_str());
        return 2;
      }
      continue;
    }
    if (a.rfind("--strength=", 0) == 0) {
      if (!aivp::ParseStrength(a.substr(11), strength)) {
        std::fprintf(stderr,
                     "error: --strength must be weak|normal|strong: %s\n",
                     a.c_str());
        return 2;
      }
      continue;
    }
    if (!a.empty() && a[0] == '-' && a != "-") {
      std::fprintf(stderr, "error: unknown option: %s\n", a.c_str());
      return 2;
    }
    positional.push_back(a);
  }
  if (positional.size() != 2) {
    PrintUsage();
    return 2;
  }

  aivp::ProtectOptions opt;
  opt.input = positional[0];
  opt.output = positional[1];
  opt.strength = strength;
  aivp::ProtectResult result;
  std::string error;
  int lastPct = -1;
  bool ok = aivp::Protect(
      opt, result,
      [&](double p) {
        int pct = static_cast<int>(p * 100);
        if (pct != lastPct) {
          lastPct = pct;
          std::printf("\rprocessing... %d%%", pct);
          std::fflush(stdout);
        }
      },
      nullptr, error);
  std::printf("\n");
  if (!ok) {
    std::fprintf(stderr, "error: %s\n", error.c_str());
    return 1;
  }
  std::printf(
      "done: %lld frames -> %s (%dx%d %dfps H.264 CRF%d + AAC-LC "
      "44.1kHz stereo %s, strength=%s%s)\n",
      result.frames, opt.output.c_str(), result.outWidth, result.outHeight,
      result.outFps, aivp::kCrf, aivp::kAudioBitrate,
      aivp::StrengthName(strength),
      result.inputHadAudio ? "" : ", silent audio track added");
  return 0;
}

}  // namespace

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

namespace {
// Command line as UTF-8 arguments (argv from the CRT would be in the
// ANSI code page and would mangle Japanese paths).
std::vector<std::string> GetUtf8Args() {
  std::vector<std::string> args;
  int argc = 0;
  LPWSTR* argvW = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argvW) {
    for (int i = 1; i < argc; ++i) {
      int n = WideCharToMultiByte(CP_UTF8, 0, argvW[i], -1, nullptr, 0,
                                  nullptr, nullptr);
      std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
      if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, argvW[i], -1, s.data(), n, nullptr,
                            nullptr);
      args.push_back(s);
    }
    LocalFree(argvW);
  }
  return args;
}
}  // namespace
#endif  // _WIN32

#if defined(_WIN32) && !defined(AIVP_CONSOLE_MAIN)
#include "gui_win32.hpp"

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCmd) {
  std::vector<std::string> args = GetUtf8Args();
  if (!args.empty()) {
    // CLI mode from the GUI binary: attach to the parent console so
    // output is visible. Note the shell does not wait for GUI-subsystem
    // processes; use aivideoprotect.exe for scripting.
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
      FILE* f = nullptr;
      freopen_s(&f, "CONOUT$", "w", stdout);
      freopen_s(&f, "CONOUT$", "w", stderr);
      SetConsoleOutputCP(CP_UTF8);
    }
    return RunCli(args);
  }
  return aivp::RunGui(instance, showCmd);
}
#else
int main(int argc, char** argv) {
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
  (void)argc;
  (void)argv;
  return RunCli(GetUtf8Args());
#else
  std::vector<std::string> args(argv + 1, argv + argc);
  return RunCli(args);
#endif
}
#endif
