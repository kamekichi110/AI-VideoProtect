// AI-VideoProtect core - strength-based invisible perturbation only.
//
// This tool does exactly one thing to the picture: it nudges the mean
// luminance difference of adjacent 20px blocks (10px when the short side
// is under 360px) toward a target of +/-D, following a fixed 32-bit
// pattern. The shift is adaptive (flat areas get less) so the change is
// hard to see, while the sign of each pair difference survives
// re-encoding / resizing well enough to be re-detected.
//
// There is deliberately no declaration card, no QR code, and no
// creator/platform personalization in this version: the pattern bits are
// derived from a fixed seed string (see kPatternSeed) so every copy made
// with this tool carries the same pattern. DecodeFrame exists so tests
// (and --selftest) can verify the pattern is really embedded; it is not
// exposed as a user feature.
//
// Honest limit: this does not technically stop AI training. It adds a
// persistent, hard-to-see perturbation plus metadata stating the
// prohibition; whether a training pipeline honors that is outside this
// tool's control. See README.md.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace aivp {

constexpr int kNBits = 32;

// Fixed pattern seed. Pattern bits = first 32 bits of
// sha256("ai-videoprotect|default"), MSB first. Documented so other
// AI-VideoProtect implementations can embed/verify the same pattern.
constexpr const char* kPatternSeed = "ai-videoprotect|default";

enum class Strength { Weak, Normal, Strong };

struct StrengthParams {
  double targetDiff;  // D: target mean-luminance difference of a block pair
  double maxShift;    // cap on per-block luminance shift (before adaptivity)
};

StrengthParams ParamsFor(Strength s);
const char* StrengthName(Strength s);  // "weak" | "normal" | "strong"
bool ParseStrength(const std::string& name, Strength& out);

// The fixed 32 pattern bits (0/1).
std::array<int, kNBits> PatternBits();
// First 4 bytes of sha256(kPatternSeed) as lowercase hex (8 chars).
std::string PatternIdHex();

int BlockSize(int width, int height);  // 20, or 10 if short side < 360

// Embeds the pattern into an RGB24 frame in place (width*height*3 bytes,
// row-major). Throws std::invalid_argument on a too-small buffer.
void EmbedFrame(uint8_t* rgb, int width, int height, Strength strength);

// Soft-vote decode of the pattern from an RGB24 frame. Returns the 32
// decoded bits; if scoreOut is non-null it receives the per-bit scores.
std::array<int, kNBits> DecodeFrame(const uint8_t* rgb, int width, int height,
                                    std::array<double, kNBits>* scoreOut);

// ---- Output specification (shared by all AI-VideoProtect versions) ----
// Resolution: short side capped at 720, aspect preserved, never upscale,
// both sides even (yuv420p). fps: 30 or 60 only (input > 30 -> 60).
// Video: H.264 libx264 CRF 18 yuv420p.
// Audio: AAC-LC 44.1kHz stereo 128kbps, always present (silence added
// when the input has no audio track).
constexpr int kShortSideCap = 720;
constexpr int kCrf = 18;
constexpr int kAudioSampleRate = 44100;
constexpr int kAudioChannels = 2;
constexpr const char* kAudioBitrate = "128k";

struct Size {
  int width;
  int height;
};
Size OutputSize(int width, int height);
int OutputFps(double inputFps);

}  // namespace aivp
