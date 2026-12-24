// AI-VideoProtect - ffmpeg/ffprobe subprocess pipeline.
//
// Pipeline: ffprobe (size/fps/duration/audio/rotation)
//   -> ffmpeg decode to RGB24 rawvideo (scale to output spec, fps
//      conversion, autorotate)
//   -> EmbedFrame per frame in this process
//   -> ffmpeg encode H.264 libx264 CRF18 yuv420p + AAC-LC 44.1kHz
//      stereo 128kbps, with prohibition metadata.
//
// Duration is unchanged (no head/tail card, no audio delay). When the
// input has no audio track, a silent AAC track is generated so the
// output always has the specified audio stream.
#pragma once

#include <atomic>
#include <functional>
#include <string>

#include "core.hpp"

namespace aivp {

struct ProtectOptions {
  std::string input;
  std::string output;
  Strength strength = Strength::Normal;
};

struct ProtectResult {
  long long frames = 0;
  int outWidth = 0;
  int outHeight = 0;
  int outFps = 0;
  bool inputHadAudio = false;
};

// progress: 0.0..1.0 estimate. cancel: when set, child processes are
// terminated and Protect returns false with error "cancelled".
// Returns true on success; on failure `error` describes what happened.
bool Protect(const ProtectOptions& opt, ProtectResult& result,
             const std::function<void(double)>& progress,
             const std::atomic<bool>* cancel, std::string& error);

// Resolves ffmpeg/ffprobe: $AIVIDEOPROTECT_FFMPEG_DIR, then
// <exe>/ffmpeg/, <exe>/vendor/ffmpeg/, <exe>/, then PATH (bare name).
std::string ToolPath(const std::string& name);

}  // namespace aivp
