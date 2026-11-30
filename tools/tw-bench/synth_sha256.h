#ifndef TWEENLANE_TOOLS_TW_BENCH_SYNTH_SHA256_H
#define TWEENLANE_TOOLS_TW_BENCH_SYNTH_SHA256_H

// Incremental SHA-256 on top of Windows CNG (BCrypt).

#include <cstddef>
#include <string>

#include <windows.h>
#include <bcrypt.h>

namespace tw::synth {

class Sha256 {
 public:
  Sha256();
  ~Sha256();
  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;

  bool ok() const { return hash_ != nullptr; }
  bool update(const void* data, std::size_t size);
  // Lowercase hex digest; empty on failure. The object cannot be used afterwards.
  std::string finish_hex();

 private:
  BCRYPT_ALG_HANDLE alg_ = nullptr;
  BCRYPT_HASH_HANDLE hash_ = nullptr;
};

}  // namespace tw::synth

#endif  // TWEENLANE_TOOLS_TW_BENCH_SYNTH_SHA256_H
