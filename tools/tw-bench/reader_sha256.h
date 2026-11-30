#ifndef TWEENLANE_TOOLS_TW_BENCH_READER_SHA256_H
#define TWEENLANE_TOOLS_TW_BENCH_READER_SHA256_H

// SHA-256 through the Windows CNG API (no code of our own for the hash itself).

#include <cstddef>
#include <cstdint>
#include <string>

#include <windows.h>

namespace tw {

class Sha256 {
 public:
  Sha256();
  ~Sha256();
  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;

  bool ok() const noexcept { return hash_ != nullptr; }
  void update(const void* data, size_t size);
  // Lowercase hex of the digest; the object cannot be used afterwards. Empty on failure.
  std::string finish_hex();

 private:
  void* alg_ = nullptr;
  void* hash_ = nullptr;
  bool failed_ = false;
};

}  // namespace tw

#endif  // TWEENLANE_TOOLS_TW_BENCH_READER_SHA256_H
