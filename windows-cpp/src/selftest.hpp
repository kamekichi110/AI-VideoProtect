// AI-VideoProtect --selftest: verifies SHA-256, NumPy permutation
// compatibility, pattern embed/decode, and the output specification
// against reference values. Returns process exit code (0 = all passed).
#pragma once

#include <functional>
#include <string>

namespace aivp {

int RunSelfTest(const std::function<void(const std::string&)>& log);

}  // namespace aivp
