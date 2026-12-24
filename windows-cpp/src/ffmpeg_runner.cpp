// AI-VideoProtect - ffmpeg/ffprobe subprocess pipeline implementation.
#include "ffmpeg_runner.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

#include "process.hpp"

namespace aivp {
namespace {

std::string Tail(const std::string& s, size_t maxLen = 500) {
  if (s.size() <= maxLen) return s;
  return s.substr(s.size() - maxLen);
}

std::string FormatSeconds(double v) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.3f", v);
  return buf;
}

struct ProbeInfo {
  int width = 0;
  int height = 0;
  double fps = 0;
  double duration = 0;
  bool hasAudio = false;
  int rotation = 0;  // display rotation in degrees, normalized 0..359
};

std::map<std::string, std::string> ParseKeyValues(const std::string& text) {
  std::map<std::string, std::string> kv;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    std::string line = text.substr(
        pos, nl == std::string::npos ? std::string::npos : nl - pos);
    pos = (nl == std::string::npos) ? text.size() : nl + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string key = line.substr(0, eq);
    // Keep the first occurrence (first video stream wins).
    if (kv.find(key) == kv.end()) kv[key] = line.substr(eq + 1);
  }
  return kv;
}

double ParseRate(const std::string& v) {
  size_t slash = v.find('/');
  if (slash == std::string::npos) return std::atof(v.c_str());
  double n = std::atof(v.substr(0, slash).c_str());
  double d = std::atof(v.substr(slash + 1).c_str());
  return d != 0 ? n / d : 0;
}

bool Probe(const std::string& src, ProbeInfo& info, std::string& error) {
  std::string out, err;
  int rc = RunCapture(
      {ToolPath("ffprobe"), "-v", "error", "-select_streams", "v:0",
       "-show_entries",
       "stream=codec_type,width,height,r_frame_rate,avg_frame_rate,duration",
       "-show_entries", "stream_tags=rotate",
       "-show_entries", "stream_side_data=rotation",
       "-show_entries", "format=duration",
       "-of", "default=noprint_wrappers=1", src},
      out, err, error);
  if (rc != 0) {
    if (error.empty())
      error = "ffprobe failed (rc=" + std::to_string(rc) + "): " + Tail(err);
    return false;
  }
  auto kv = ParseKeyValues(out);
  if (kv["codec_type"] != "video" || kv["width"].empty()) {
    error = "no video stream found in input";
    return false;
  }
  info.width = std::atoi(kv["width"].c_str());
  info.height = std::atoi(kv["height"].c_str());
  info.fps = ParseRate(kv["r_frame_rate"]);
  if (info.fps <= 0) info.fps = ParseRate(kv["avg_frame_rate"]);
  if (info.fps <= 0) info.fps = 30;
  info.duration = std::atof(kv["duration"].c_str());
  if (!kv["TAG:rotate"].empty())
    info.rotation = std::atoi(kv["TAG:rotate"].c_str());
  if (!kv["rotation"].empty())
    // side_data rotation has the opposite sign of display rotation.
    info.rotation = -std::atoi(kv["rotation"].c_str());
  info.rotation = ((info.rotation % 360) + 360) % 360;
  if (info.width <= 0 || info.height <= 0) {
    error = "could not determine video dimensions";
    return false;
  }

  // Audio presence, probed separately so stream order cannot confuse us.
  rc = RunCapture({ToolPath("ffprobe"), "-v", "error", "-select_streams",
                   "a:0", "-show_entries", "stream=codec_type", "-of",
                   "default=noprint_wrappers=1", src},
                  out, err, error);
  info.hasAudio = (rc == 0 && out.find("codec_type=audio") != std::string::npos);
  error.clear();
  return true;
}

}  // namespace

std::string ToolPath(const std::string& name) {
#ifdef _WIN32
  const std::string exe = name + ".exe";
#else
  const std::string exe = name;
#endif
  std::vector<std::string> dirs;
  if (const char* env = std::getenv("AIVIDEOPROTECT_FFMPEG_DIR"))
    if (*env) dirs.push_back(env);
  if (const char* env = std::getenv("FRAMEPROTECT_FFMPEG_DIR"))
    if (*env) dirs.push_back(env);
  std::string base = ExeDir();
  if (!base.empty()) {
    dirs.push_back(base + "/ffmpeg");
    dirs.push_back(base + "/vendor/ffmpeg");
    dirs.push_back(base);
  }
  for (const auto& d : dirs) {
    std::string p = d + "/" + exe;
    if (FileExists(p)) return p;
  }
  return name;  // fall back to PATH
}

bool Protect(const ProtectOptions& opt, ProtectResult& result,
             const std::function<void(double)>& progress,
             const std::atomic<bool>* cancel, std::string& error) {
  if (opt.input.empty() || opt.output.empty()) {
    error = "input and output are required";
    return false;
  }
  if (opt.input == opt.output) {
    error = "input and output are the same file (source is never overwritten)";
    return false;
  }
  ProbeInfo info;
  if (!Probe(opt.input, info, error)) return false;

  // ffmpeg autorotates by default, so output dimensions follow the
  // display orientation.
  int dispW = info.width, dispH = info.height;
  if (info.rotation == 90 || info.rotation == 270) std::swap(dispW, dispH);
  Size out = OutputSize(dispW, dispH);
  int outFps = OutputFps(info.fps);
  double totalSeconds = info.duration;
  long long estFrames =
      std::max(1LL, static_cast<long long>(std::llround(info.duration * outFps)));

  result.outWidth = out.width;
  result.outHeight = out.height;
  result.outFps = outFps;
  result.inputHadAudio = info.hasAudio;

  const std::string vf = "scale=" + std::to_string(out.width) + ":" +
                         std::to_string(out.height) +
                         ":flags=lanczos,fps=" + std::to_string(outFps) +
                         ",setsar=1";
  Process dec;
  if (!dec.Start({ToolPath("ffmpeg"), "-v", "error", "-i", opt.input,
                  "-map", "0:v:0", "-vf", vf, "-f", "rawvideo",
                  "-pix_fmt", "rgb24", "-"},
                 /*stdinPipe=*/false, /*stdoutPipe=*/true, error)) {
    error = "failed to start ffmpeg (decoder): " + error;
    return false;
  }

  std::vector<std::string> encArgs = {
      ToolPath("ffmpeg"), "-y", "-v", "error",
      "-f", "rawvideo", "-pix_fmt", "rgb24",
      "-s", std::to_string(out.width) + "x" + std::to_string(out.height),
      "-r", std::to_string(outFps), "-i", "-",
      "-i", opt.input};
  if (!info.hasAudio) {
    // Silent track so the output always carries the specified AAC stream.
    encArgs.insert(encArgs.end(),
                   {"-f", "lavfi", "-i",
                    "anullsrc=channel_layout=stereo:sample_rate=" +
                        std::to_string(kAudioSampleRate)});
  }
  encArgs.insert(encArgs.end(), {"-map", "0:v"});
  // Audio normalized explicitly to AAC-LC 44.1kHz stereo 128kbps.
  // aresample async absorbs timestamp drift; apad+atrim pins the length
  // to the (unchanged) video duration. No delay: duration is unchanged.
  const bool knownDuration = totalSeconds > 0;
  std::string audioFilter =
      "aresample=" + std::to_string(kAudioSampleRate) +
      ":async=1000:first_pts=0,apad";
  if (knownDuration) audioFilter += ",atrim=0:" + FormatSeconds(totalSeconds);
  if (info.hasAudio) {
    encArgs.insert(encArgs.end(), {"-map", "1:a:0", "-af", audioFilter});
  } else if (knownDuration) {
    encArgs.insert(encArgs.end(),
                   {"-map", "2:a:0", "-af",
                    "atrim=0:" + FormatSeconds(totalSeconds)});
  } else {
    encArgs.insert(encArgs.end(), {"-map", "2:a:0"});
  }
  const std::string decl =
      "Do not use this video for AI training. / AI学習利用禁止";
  encArgs.insert(
      encArgs.end(),
      {"-c:v", "libx264", "-crf", std::to_string(kCrf), "-pix_fmt", "yuv420p",
       "-c:a", "aac", "-profile:a", "aac_low", "-b:a", kAudioBitrate,
       "-ar", std::to_string(kAudioSampleRate),
       "-ac", std::to_string(kAudioChannels),
       "-map_metadata", "-1", "-map_chapters", "-1",
       "-metadata", "comment=" + decl,
       "-metadata", "description=" + decl,
       "-metadata", "ai_training=prohibited",
       "-metadata", "ai_video_protect=1",
       "-metadata",
       std::string("ai_video_protect_strength=") + StrengthName(opt.strength),
       "-movflags", "+use_metadata_tags"});
  if (knownDuration) {
    encArgs.insert(encArgs.end(), {"-t", FormatSeconds(totalSeconds)});
  } else {
    // Duration unknown (rare containers): let the video stream bound the
    // apad'ed audio instead of an explicit -t.
    encArgs.push_back("-shortest");
  }
  encArgs.push_back(opt.output);

  Process enc;
  if (!enc.Start(encArgs, /*stdinPipe=*/true, /*stdoutPipe=*/false, error)) {
    error = "failed to start ffmpeg (encoder): " + error;
    dec.Terminate();
    dec.Wait();
    return false;
  }

  const size_t frameBytes =
      static_cast<size_t>(out.width) * out.height * 3;
  std::vector<uint8_t> frame(frameBytes);
  long long frames = 0;
  bool cancelled = false;
  bool writeFailed = false;
  for (;;) {
    if (cancel && cancel->load()) {
      cancelled = true;
      break;
    }
    size_t read = dec.ReadExact(frame.data(), frameBytes);
    if (read < frameBytes) break;
    EmbedFrame(frame.data(), out.width, out.height, opt.strength);
    if (!enc.WriteAll(frame.data(), frameBytes)) {
      writeFailed = true;
      break;
    }
    ++frames;
    if (progress)
      progress(std::min(1.0, static_cast<double>(frames) / estFrames));
  }
  result.frames = frames;

  if (cancelled || writeFailed) {
    dec.Terminate();
    enc.Terminate();
  }
  enc.CloseStdin();
  int encRc = enc.Wait();
  int decRc = dec.Wait();

  if (cancelled) {
    error = "cancelled";
    return false;
  }
  if (encRc != 0) {
    error = "ffmpeg encode failed (rc=" + std::to_string(encRc) +
            "): " + Tail(enc.StderrText());
    return false;
  }
  if (frames == 0) {
    error = "no frames decoded (ffmpeg decoder rc=" +
            std::to_string(decRc) + "): " + Tail(dec.StderrText());
    return false;
  }
  if (progress) progress(1.0);
  return true;
}

}  // namespace aivp
