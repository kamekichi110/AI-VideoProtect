// AI-VideoProtect - NumPy default_rng(7).permutation(n) reproduction.
//
// The reference (Python) implementation assigns perturbation-pattern bits
// to block-pair slots with np.random.default_rng(7).permutation(n), so any
// port that wants decode-compatible output must reproduce NumPy's
// SeedSequence + PCG64 + shuffle bounded-random generation bit-for-bit.
// This is a C++ port of the verified C# implementation
// (NumpyPermutation.cs in the predecessor project), which was checked
// against NumPy 1.26.4 for pool / generate_state / random_raw /
// permutation(n), n = 2,3,4,5,17,100,999,2304,4608,10368,18432,50000.
// --selftest re-checks representative values.
//
// MSVC has no unsigned __int128, so 128-bit arithmetic is done with a
// small portable U128 struct (see .cpp).
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace aivp {

// default_rng(seed).permutation(n): Fisher-Yates with NumPy's bounded
// random numbers. n may be 0 or 1 (returns identity).
std::vector<int> NumpyPermutation(int n, uint32_t seed = 7);

// Exposed for --selftest verification against NumPy reference values.
std::array<uint32_t, 4> NumpySeedPool(uint32_t seed);
std::vector<uint32_t> NumpyGenerateState(const std::array<uint32_t, 4>& pool,
                                         int nWords);
std::vector<uint64_t> NumpyRandomRaw(uint32_t seed, int count);

}  // namespace aivp
