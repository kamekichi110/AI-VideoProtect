// AI-VideoProtect - minimal cross-platform subprocess with pipes.
//
// Just enough to drive ffmpeg/ffprobe as child processes:
//   - optional stdin pipe (raw frames into the encoder)
//   - optional stdout pipe (raw frames out of the decoder / probe text)
//   - stderr always captured on a background thread so a chatty child
//     can never deadlock against a full pipe buffer
// Arguments are passed as an argv array (no shell), UTF-8 encoded; on
// Windows they are converted to UTF-16 and quoted per CreateProcess rules
// so paths with spaces or Japanese characters survive.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace aivp {

class Process {
 public:
  Process();
  ~Process();
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;

  // Starts args[0] with the given arguments. Returns false and sets
  // `error` on failure (e.g. executable not found).
  bool Start(const std::vector<std::string>& args, bool stdinPipe,
             bool stdoutPipe, std::string& error);

  // Writes all bytes to the child's stdin. False on broken pipe/error.
  bool WriteAll(const uint8_t* data, size_t size);
  void CloseStdin();

  // Reads up to `size` bytes from the child's stdout; returns the number
  // of bytes read (short only at EOF/error). Use ReadExact for frames.
  size_t ReadSome(uint8_t* data, size_t size);
  size_t ReadExact(uint8_t* data, size_t size);

  // Waits for exit; returns the exit code (128+signal on POSIX).
  int Wait();
  // Kills the child (used on cancel / error paths). Safe to call twice.
  void Terminate();

  std::string StderrText() const;
  bool running() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Runs a tool to completion capturing stdout. Returns exit code, or -1
// when the process could not be started (error set).
int RunCapture(const std::vector<std::string>& args, std::string& stdoutText,
               std::string& stderrText, std::string& error);

// Directory containing the running executable (UTF-8, no trailing slash),
// or "" when it cannot be determined. Used to find a bundled ffmpeg/.
std::string ExeDir();

bool FileExists(const std::string& path);

}  // namespace aivp
