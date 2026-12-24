// AI-VideoProtect - NumPy SeedSequence + PCG64 + shuffle reproduction.
// See numpy_permutation.hpp for why bit-exactness matters.
#include "numpy_permutation.hpp"

#include <utility>

namespace aivp {
namespace {

constexpr uint32_t kInitA = 0x43b0d7e5;
constexpr uint32_t kMultA = 0x931e8875;
constexpr uint32_t kInitB = 0x8b51f9dd;
constexpr uint32_t kMultB = 0x58f38ded;
constexpr uint32_t kMixMultL = 0xca01f9dd;
constexpr uint32_t kMixMultR = 0x4973f715;
constexpr int kXShift = 16;
constexpr int kPoolSize = 4;

// Minimal unsigned 128-bit integer (MSVC has no __int128).
struct U128 {
  uint64_t lo = 0;
  uint64_t hi = 0;
};

U128 Add(U128 a, U128 b) {
  U128 r;
  r.lo = a.lo + b.lo;
  r.hi = a.hi + b.hi + (r.lo < a.lo ? 1 : 0);
  return r;
}

// Low 128 bits of a * b, via 32-bit limbs.
U128 Mul(U128 a, U128 b) {
  const uint64_t aLimb[4] = {a.lo & 0xffffffffULL, a.lo >> 32,
                             a.hi & 0xffffffffULL, a.hi >> 32};
  const uint64_t bLimb[4] = {b.lo & 0xffffffffULL, b.lo >> 32,
                             b.hi & 0xffffffffULL, b.hi >> 32};
  uint64_t rLimb[4] = {0, 0, 0, 0};
  for (int i = 0; i < 4; ++i) {
    uint64_t carry = 0;
    for (int j = 0; j + i < 4; ++j) {
      // aLimb[i]*bLimb[j] < 2^64, plus rLimb and carry (< 2^32 each)
      // cannot overflow: max is (2^32-1)^2 + 2*(2^32-1) = 2^64 - 1.
      uint64_t cur = aLimb[i] * bLimb[j] + rLimb[i + j] + carry;
      rLimb[i + j] = cur & 0xffffffffULL;
      carry = cur >> 32;
    }
  }
  U128 r;
  r.lo = rLimb[0] | (rLimb[1] << 32);
  r.hi = rLimb[2] | (rLimb[3] << 32);
  return r;
}

U128 Shl1(U128 a) {
  U128 r;
  r.lo = a.lo << 1;
  r.hi = (a.hi << 1) | (a.lo >> 63);
  return r;
}

// PCG64 multiplier: 0x2360ed051fc65da44385df649fccf645
constexpr U128 kPcgMult{4865540595714422341ULL, 2549297995355413924ULL};

uint32_t HashMix(uint32_t value, uint32_t& hashConst) {
  uint32_t v = value ^ hashConst;
  hashConst *= kMultA;
  v *= hashConst;
  v ^= v >> kXShift;
  return v;
}

uint32_t Mix(uint32_t x, uint32_t y) {
  uint32_t r = kMixMultL * x - kMixMultR * y;
  r ^= r >> kXShift;
  return r;
}

class Pcg64 {
 public:
  explicit Pcg64(uint32_t seed) {
    auto w32 = NumpyGenerateState(NumpySeedPool(seed), 8);
    uint64_t w[4];
    for (int i = 0; i < 4; ++i)
      w[i] = static_cast<uint64_t>(w32[2 * i]) |
             (static_cast<uint64_t>(w32[2 * i + 1]) << 32);
    // NumPy PCG64 initstate / initseq assembly.
    U128 initState{w[1], w[0]};
    U128 initSeq{w[3], w[2]};
    inc_ = Shl1(initSeq);
    inc_.lo |= 1;
    state_ = U128{0, 0};
    Step();
    state_ = Add(state_, initState);
    Step();
  }

  uint64_t Next64() {
    Step();  // NumPy advances first, then outputs from the new state.
    uint64_t x = state_.hi ^ state_.lo;
    int rot = static_cast<int>(state_.hi >> 58);  // state >> 122
    return (x >> rot) | (x << ((-rot) & 63));
  }

  uint32_t Next32() {
    if (hasUInt32_) {
      hasUInt32_ = false;
      return buffered_;
    }
    uint64_t x = Next64();
    hasUInt32_ = true;
    buffered_ = static_cast<uint32_t>(x >> 32);  // high half kept for next
    return static_cast<uint32_t>(x);             // low half returned first
  }

  // NumPy shuffle bounded random: mask + rejection sampling (32-bit).
  uint32_t Bounded32(uint32_t bound) {
    uint32_t mask = bound - 1;
    mask |= mask >> 1;
    mask |= mask >> 2;
    mask |= mask >> 4;
    mask |= mask >> 8;
    mask |= mask >> 16;
    for (;;) {
      uint32_t v = Next32() & mask;
      if (v < bound) return v;
    }
  }

 private:
  void Step() { state_ = Add(Mul(state_, kPcgMult), inc_); }

  U128 state_{};
  U128 inc_{};
  bool hasUInt32_ = false;
  uint32_t buffered_ = 0;
};

}  // namespace

std::array<uint32_t, 4> NumpySeedPool(uint32_t seed) {
  uint32_t hc = kInitA;
  std::array<uint32_t, 4> pool{};
  for (int i = 0; i < kPoolSize; ++i)
    pool[i] = HashMix(i == 0 ? seed : 0u, hc);
  for (int src = 0; src < kPoolSize; ++src)
    for (int dst = 0; dst < kPoolSize; ++dst)
      if (src != dst) pool[dst] = Mix(pool[dst], HashMix(pool[src], hc));
  return pool;
}

std::vector<uint32_t> NumpyGenerateState(const std::array<uint32_t, 4>& pool,
                                         int nWords) {
  std::vector<uint32_t> out(nWords);
  uint32_t hc = kInitB;
  for (int i = 0; i < nWords; ++i) {
    uint32_t v = pool[i % kPoolSize] ^ hc;
    hc *= kMultB;
    v *= hc;
    v ^= v >> kXShift;
    out[i] = v;
  }
  return out;
}

std::vector<uint64_t> NumpyRandomRaw(uint32_t seed, int count) {
  Pcg64 rng(seed);
  std::vector<uint64_t> out;
  out.reserve(count);
  for (int i = 0; i < count; ++i) out.push_back(rng.Next64());
  return out;
}

std::vector<int> NumpyPermutation(int n, uint32_t seed) {
  std::vector<int> a(n);
  for (int i = 0; i < n; ++i) a[i] = i;
  if (n <= 1) return a;
  Pcg64 rng(seed);
  // Fisher-Yates, same direction as NumPy Generator.shuffle.
  for (int i = n - 1; i > 0; --i) {
    int j = static_cast<int>(rng.Bounded32(static_cast<uint32_t>(i + 1)));
    std::swap(a[i], a[j]);
  }
  return a;
}

}  // namespace aivp
