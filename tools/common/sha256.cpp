#include "sha256.h"

#include <cstdint>

#include <windows.h>
#include <bcrypt.h>

namespace tw {

Sha256::Sha256() {
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return;
  alg_ = alg;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) != 0) return;
  hash_ = hash;
}

Sha256::~Sha256() {
  if (hash_ != nullptr) BCryptDestroyHash(hash_);
  if (alg_ != nullptr) BCryptCloseAlgorithmProvider(alg_, 0);
}

bool Sha256::update(const void* data, size_t size) {
  if (hash_ == nullptr || failed_) return false;
  const auto* p = static_cast<const uint8_t*>(data);
  while (size > 0) {
    const ULONG chunk = size > (1u << 30) ? (1u << 30) : static_cast<ULONG>(size);
    if (BCryptHashData(hash_, const_cast<PUCHAR>(p), chunk, 0) != 0) {
      failed_ = true;
      return false;
    }
    p += chunk;
    size -= chunk;
  }
  return true;
}

std::string Sha256::finish_hex() {
  if (hash_ == nullptr || failed_) return std::string();
  uint8_t digest[32];
  if (BCryptFinishHash(hash_, digest, sizeof(digest), 0) != 0) return std::string();
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : digest) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 15]);
  }
  return out;
}

}  // namespace tw
