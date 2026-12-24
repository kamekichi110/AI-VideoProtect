// AI-VideoProtect - portable SHA-256 (FIPS 180-4), no external dependency.
// Used only to derive the fixed 32-bit perturbation pattern from a seed
// string, so a small self-contained implementation is preferable to
// pulling in BCrypt/OpenSSL. Verified against known test vectors in
// --selftest.
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace aivp {

// Returns the 32-byte SHA-256 digest of the given byte string.
std::array<uint8_t, 32> Sha256(const std::string& input);

// Lowercase hex of the first `bytes` bytes of Sha256(input).
std::string Sha256HexPrefix(const std::string& input, size_t bytes);

}  // namespace aivp
