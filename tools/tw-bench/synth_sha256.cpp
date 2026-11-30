#include "synth_sha256.h"

#include <cstdint>
#include <vector>

namespace tw::synth {

Sha256::Sha256() {
  if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) ||
      !BCRYPT_SUCCESS(BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0))) {
    hash_ = nullptr;
  }
}

Sha256::~Sha256() {
  if (hash_ != nullptr) BCryptDestroyHash(hash_);
  if (alg_ != nullptr) BCryptCloseAlgorithmProvider(alg_, 0);
}

bool Sha256::update(const void* data, std::size_t size) {
  if (hash_ == nullptr) return false;
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  while (size > 0) {  // BCryptHashData takes a 32-bit length
    const ULONG chunk = size > (1u << 30) ? (1u << 30) : static_cast<ULONG>(size);
    if (!BCRYPT_SUCCESS(BCryptHashData(hash_, const_cast<PUCHAR>(bytes), chunk, 0))) return false;
    bytes += chunk;
    size -= chunk;
  }
  return true;
}

std::string Sha256::finish_hex() {
  if (hash_ == nullptr) return {};
  std::uint8_t digest[32];
  if (!BCRYPT_SUCCESS(BCryptFinishHash(hash_, digest, sizeof(digest), 0))) return {};
  static const char* const kHex = "0123456789abcdef";
  std::string out;
  for (std::uint8_t b : digest) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 15]);
  }
  return out;
}

}  // namespace tw::synth
