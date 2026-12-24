// AI-VideoProtect core implementation. Algorithm matches the reference
// Python implementation (frameprotect_core.py) operation for operation,
// including the two relaxation passes and truncation on write-back, so
// output stays decode-compatible with it.
#include "core.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "numpy_permutation.hpp"
#include "sha256.hpp"

namespace aivp {

StrengthParams ParamsFor(Strength s) {
  switch (s) {
    case Strength::Weak: return {6.0, 4.5};
    case Strength::Normal: return {8.0, 5.5};
    case Strength::Strong: return {10.0, 7.0};
  }
  return {8.0, 5.5};
}

const char* StrengthName(Strength s) {
  switch (s) {
    case Strength::Weak: return "weak";
    case Strength::Normal: return "normal";
    case Strength::Strong: return "strong";
  }
  return "normal";
}

bool ParseStrength(const std::string& name, Strength& out) {
  if (name == "weak") { out = Strength::Weak; return true; }
  if (name == "normal") { out = Strength::Normal; return true; }
  if (name == "strong") { out = Strength::Strong; return true; }
  return false;
}

std::array<int, kNBits> PatternBits() {
  auto h = Sha256(kPatternSeed);
  std::array<int, kNBits> bits{};
  for (int i = 0; i < kNBits; ++i)
    bits[i] = (h[i / 8] >> (7 - i % 8)) & 1;
  return bits;
}

std::string PatternIdHex() { return Sha256HexPrefix(kPatternSeed, 4); }

int BlockSize(int width, int height) {
  return std::min(width, height) >= 360 ? 20 : 10;
}

namespace {

struct Pair {
  int a;  // block index r1*cols+c1
  int b;  // block index r2*cols+c2
};

// Slot layout + bit assignment for one frame size. Cached because every
// frame of a video shares the same size; recomputing the permutation per
// frame would dominate the runtime.
struct Plan {
  int block = 20;
  int rows = 0;
  int cols = 0;
  std::vector<Pair> pairs;
  std::vector<int> perm;  // slot k -> pattern bit perm[k] % kNBits
};

const Plan& PlanFor(int width, int height) {
  static std::mutex mu;
  static std::map<std::pair<int, int>, Plan> cache;
  std::lock_guard<std::mutex> lock(mu);
  auto key = std::make_pair(width, height);
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;

  Plan plan;
  plan.block = BlockSize(width, height);
  plan.rows = height / plan.block;
  plan.cols = width / plan.block;
  // Horizontal pairs first, then vertical pairs (reference order).
  for (int r = 0; r < plan.rows; ++r)
    for (int c = 0; c + 1 < plan.cols; c += 2)
      plan.pairs.push_back({r * plan.cols + c, r * plan.cols + c + 1});
  for (int r = 0; r + 1 < plan.rows; r += 2)
    for (int c = 0; c < plan.cols; ++c)
      plan.pairs.push_back({r * plan.cols + c, (r + 1) * plan.cols + c});
  plan.perm = NumpyPermutation(static_cast<int>(plan.pairs.size()));
  auto inserted = cache.emplace(key, std::move(plan));
  return inserted.first->second;
}

// Per-block mean luminance (and stddev when needStd) over the block grid.
void Grid(const uint8_t* rgb, int width, const Plan& plan, bool needStd,
          std::vector<double>& mean, std::vector<double>& stddev) {
  const int s = plan.block;
  mean.assign(static_cast<size_t>(plan.rows) * plan.cols, 0.0);
  if (needStd) stddev.assign(mean.size(), 0.0);
  for (int r = 0; r < plan.rows; ++r) {
    for (int c = 0; c < plan.cols; ++c) {
      double sum = 0.0, sq = 0.0;
      for (int y = 0; y < s; ++y) {
        const uint8_t* row =
            rgb + (static_cast<size_t>(r * s + y) * width + c * s) * 3;
        for (int x = 0; x < s; ++x) {
          const uint8_t* px = row + x * 3;
          double lum = (px[0] + px[1] + px[2]) / 3.0;
          sum += lum;
          if (needStd) sq += lum * lum;
        }
      }
      double m = sum / (s * s);
      size_t idx = static_cast<size_t>(r) * plan.cols + c;
      mean[idx] = m;
      if (needStd) {
        double var = sq / (s * s) - m * m;
        stddev[idx] = std::sqrt(std::max(0.0, var));
      }
    }
  }
}

uint8_t ClampTrunc(double v) {
  // Reference implementation clips to [0,255] then truncates to uint8.
  int iv = static_cast<int>(v);
  if (iv < 0) iv = 0;
  if (iv > 255) iv = 255;
  return static_cast<uint8_t>(iv);
}

void CheckBuffer(const uint8_t* rgb, int width, int height) {
  if (rgb == nullptr || width <= 0 || height <= 0)
    throw std::invalid_argument("invalid RGB24 frame");
}

}  // namespace

void EmbedFrame(uint8_t* rgb, int width, int height, Strength strength) {
  CheckBuffer(rgb, width, height);
  const StrengthParams params = ParamsFor(strength);
  const auto bits = PatternBits();
  const Plan& plan = PlanFor(width, height);
  if (plan.rows == 0 || plan.cols == 0 || plan.pairs.empty()) return;

  std::vector<double> mean, stddev;
  Grid(rgb, width, plan, /*needStd=*/true, mean, stddev);
  std::vector<double> delta(mean.size(), 0.0);

  for (int iter = 0; iter < 2; ++iter) {  // average out H/V interference
    std::vector<double> step(mean.size(), 0.0);
    for (size_t k = 0; k < plan.pairs.size(); ++k) {
      const int a = plan.pairs[k].a;
      const int b = plan.pairs[k].b;
      double target = bits[plan.perm[k] % kNBits] ? params.targetDiff
                                                  : -params.targetDiff;
      double lim = params.maxShift *
                   (0.35 + 0.65 * std::min(1.0, (stddev[a] + stddev[b]) / 50.0));
      double cur = (mean[a] + delta[a]) - (mean[b] + delta[b]);
      double adj = std::clamp((target - cur) / 2.0, -lim, lim);
      step[a] += adj;
      step[b] -= adj;
    }
    // Each block takes part in up to two pairs; apply the average.
    for (size_t i = 0; i < delta.size(); ++i) delta[i] += step[i] / 2.0;
  }

  const int s = plan.block;
  for (int r = 0; r < plan.rows; ++r) {
    for (int c = 0; c < plan.cols; ++c) {
      double dv = delta[static_cast<size_t>(r) * plan.cols + c];
      if (dv == 0.0) continue;
      for (int y = 0; y < s; ++y) {
        uint8_t* row = rgb + (static_cast<size_t>(r * s + y) * width + c * s) * 3;
        for (int x = 0; x < s; ++x) {
          uint8_t* px = row + x * 3;
          px[0] = ClampTrunc(px[0] + dv);
          px[1] = ClampTrunc(px[1] + dv);
          px[2] = ClampTrunc(px[2] + dv);
        }
      }
    }
  }
}

std::array<int, kNBits> DecodeFrame(const uint8_t* rgb, int width, int height,
                                    std::array<double, kNBits>* scoreOut) {
  CheckBuffer(rgb, width, height);
  const Plan& plan = PlanFor(width, height);
  std::vector<double> mean, stddev;
  Grid(rgb, width, plan, /*needStd=*/false, mean, stddev);
  std::array<double, kNBits> score{};
  score.fill(0.0);
  for (size_t k = 0; k < plan.pairs.size(); ++k)
    score[plan.perm[k] % kNBits] += mean[plan.pairs[k].a] - mean[plan.pairs[k].b];
  std::array<int, kNBits> bits{};
  for (int i = 0; i < kNBits; ++i) bits[i] = score[i] > 0 ? 1 : 0;
  if (scoreOut) *scoreOut = score;
  return bits;
}

namespace {
int EvenDown(int v) { return std::max(2, v - (v % 2)); }
int EvenRound(double v) {
  int r = static_cast<int>(std::round(v));
  if (r % 2 != 0) r += (v >= r) ? 1 : -1;
  return std::max(2, r);
}
}  // namespace

Size OutputSize(int width, int height) {
  int shortSide = std::min(width, height);
  if (shortSide <= kShortSideCap) return {EvenDown(width), EvenDown(height)};
  double scale = static_cast<double>(kShortSideCap) / shortSide;
  return {EvenRound(width * scale), EvenRound(height * scale)};
}

int OutputFps(double inputFps) { return inputFps > 30.0 ? 60 : 30; }

}  // namespace aivp
