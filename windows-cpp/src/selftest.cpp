// AI-VideoProtect --selftest implementation.
// Reference values were generated with Python (hashlib / numpy 1.26.4)
// and match the verified C# port's SelfTest where they overlap.
#include "selftest.hpp"

#include <algorithm>
#include <numeric>
#include <vector>

#include "core.hpp"
#include "numpy_permutation.hpp"
#include "sha256.hpp"

namespace aivp {
namespace {

// Textured deterministic frame. (A smooth full-range gradient is a
// pathological case for this algorithm - inherent pair differences far
// exceed the shift cap - and fails identically in the Python reference;
// real footage and flat frames round-trip at 32/32.)
std::vector<uint8_t> SyntheticFrame(int w, int h) {
  std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      size_t i = (static_cast<size_t>(y) * w + x) * 3;
      rgb[i] = static_cast<uint8_t>(
          (x * 37 + y * 91 + ((x >> 3) * (y >> 3)) * 53) % 256);
      rgb[i + 1] = static_cast<uint8_t>(
          (x * 17 + y * 57 + ((x >> 4) + (y >> 2)) * 29) % 256);
      rgb[i + 2] = static_cast<uint8_t>(
          (x * 71 + y * 13 + ((x >> 2) * (y >> 4)) * 41) % 256);
    }
  }
  return rgb;
}

int MatchCount(const std::array<int, kNBits>& a,
               const std::array<int, kNBits>& b) {
  int n = 0;
  for (int i = 0; i < kNBits; ++i) n += (a[i] == b[i]) ? 1 : 0;
  return n;
}

}  // namespace

int RunSelfTest(const std::function<void(const std::string&)>& log) {
  int failures = 0;
  auto expect = [&](bool ok, const std::string& name) {
    log(std::string("selftest: ") + (ok ? "ok   " : "FAIL ") + name);
    if (!ok) ++failures;
  };

  // SHA-256 known vectors.
  expect(Sha256HexPrefix("", 32) ==
             "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
         "sha256(\"\")");
  expect(Sha256HexPrefix("abc", 32) ==
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
         "sha256(\"abc\")");
  // Pattern seed id: sha256("ai-videoprotect|default") first 4 bytes.
  log("selftest: pattern id = " + PatternIdHex());

  // NumPy SeedSequence(7) pool / generate_state(8).
  auto pool = NumpySeedPool(7);
  expect(pool == std::array<uint32_t, 4>{1898436647, 3671616036, 1028708257,
                                         1005235980},
         "SeedSequence pool");
  auto state = NumpyGenerateState(pool, 8);
  expect(state == std::vector<uint32_t>{2083679832, 3939563265, 4185785210,
                                        142198000, 1732601695, 1648004171,
                                        1614310572, 3007594413},
         "SeedSequence generate_state");

  // PCG64 random_raw, first 5.
  auto raw = NumpyRandomRaw(7, 5);
  expect(raw == std::vector<uint64_t>{11530976094092348043ULL,
                                      16550673365885938325ULL,
                                      14308875409591826786ULL,
                                      4154339397315733314ULL,
                                      5537090637313560901ULL},
         "PCG64 random_raw");

  // default_rng(7).permutation(20) and head of permutation(2304)
  // (2304 = slot count of a 720x1280 frame).
  expect(NumpyPermutation(20) ==
             std::vector<int>{3, 8, 12, 13, 14, 16, 10, 15, 1, 6,
                              0, 7, 4, 18, 5, 19, 17, 2, 9, 11},
         "permutation(20)");
  auto perm2304 = NumpyPermutation(2304);
  expect(std::vector<int>(perm2304.begin(), perm2304.begin() + 8) ==
             std::vector<int>{1976, 1650, 188, 612, 1230, 1594, 1009, 2117},
         "permutation(2304) head");
  // Permutation sanity for a large n (bijection).
  auto permBig = NumpyPermutation(50000);
  std::vector<int> sorted = permBig;
  std::sort(sorted.begin(), sorted.end());
  std::vector<int> identity(50000);
  std::iota(identity.begin(), identity.end(), 0);
  expect(sorted == identity, "permutation(50000) is a bijection");

  // Output specification.
  Size s1 = OutputSize(1920, 1080);
  expect(s1.width == 1280 && s1.height == 720, "1920x1080 -> 1280x720");
  Size s2 = OutputSize(1080, 1920);
  expect(s2.width == 720 && s2.height == 1280, "1080x1920 -> 720x1280");
  Size s3 = OutputSize(640, 360);
  expect(s3.width == 640 && s3.height == 360, "640x360 not upscaled");
  Size s4 = OutputSize(3840, 2160);
  expect(s4.width == 1280 && s4.height == 720, "3840x2160 -> 1280x720");
  Size s5 = OutputSize(641, 361);
  expect(s5.width == 640 && s5.height == 360, "odd size rounded to even");
  expect(OutputFps(24) == 30 && OutputFps(30) == 30 &&
             OutputFps(59.94) == 60 && OutputFps(120) == 60,
         "fps 30/60 conversion");

  // Strength parameters.
  expect(ParamsFor(Strength::Weak).targetDiff == 6.0 &&
             ParamsFor(Strength::Weak).maxShift == 4.5 &&
             ParamsFor(Strength::Normal).targetDiff == 8.0 &&
             ParamsFor(Strength::Normal).maxShift == 5.5 &&
             ParamsFor(Strength::Strong).targetDiff == 10.0 &&
             ParamsFor(Strength::Strong).maxShift == 7.0,
         "strength parameters weak/normal/strong");

  // Embed -> decode round trip at every strength, portrait + landscape +
  // small (10px block) sizes.
  const auto bits = PatternBits();
  const struct {
    int w, h;
  } sizes[] = {{720, 1280}, {1280, 720}, {640, 360}, {320, 240}};
  for (auto sz : sizes) {
    for (Strength st :
         {Strength::Weak, Strength::Normal, Strength::Strong}) {
      auto frame = SyntheticFrame(sz.w, sz.h);
      EmbedFrame(frame.data(), sz.w, sz.h, st);
      auto dec = DecodeFrame(frame.data(), sz.w, sz.h, nullptr);
      int match = MatchCount(dec, bits);
      expect(match == kNBits,
             "embed/decode " + std::to_string(sz.w) + "x" +
                 std::to_string(sz.h) + " " + StrengthName(st) + " match " +
                 std::to_string(match) + "/" + std::to_string(kNBits));
    }
  }

  log(failures == 0 ? "selftest: all passed"
                    : "selftest: " + std::to_string(failures) + " FAILURES");
  return failures == 0 ? 0 : 1;
}

}  // namespace aivp
