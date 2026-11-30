// Checks tw::Sha256 against the FIPS 180-4 example vectors, whole and in pieces.

#include "sha256.h"

#include <algorithm>
#include <cstddef>
#include <string>

#include "check.h"

namespace {

// Feeds `text` in pieces of `piece` bytes.
std::string hash_in_pieces(const std::string& text, std::size_t piece) {
  tw::Sha256 sha;
  TW_CHECK(sha.ok());
  for (std::size_t at = 0; at < text.size(); at += piece) {
    TW_CHECK(sha.update(text.data() + at, std::min(piece, text.size() - at)));
  }
  return sha.finish_hex();
}

void test_empty() {
  tw::Sha256 sha;
  TW_CHECK(sha.finish_hex() ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  tw::Sha256 zero_bytes;  // an update of no bytes changes nothing
  TW_CHECK(zero_bytes.update("x", 0));
  TW_CHECK(zero_bytes.finish_hex() ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

void test_abc() {
  TW_CHECK(hash_in_pieces("abc", 3) ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

void test_chunked_update() {
  // The 448-bit FIPS message, which needs a second block for the padding.
  const std::string text = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  const char* const expected = "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1";
  TW_CHECK(hash_in_pieces(text, text.size()) == expected);
  TW_CHECK(hash_in_pieces(text, 1) == expected);
  TW_CHECK(hash_in_pieces(text, 7) == expected);
  TW_CHECK(hash_in_pieces(text, 64) == expected);
}

void test_million_a() {
  const std::string text(1000000, 'a');
  TW_CHECK(hash_in_pieces(text, 4096) ==
           "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

}  // namespace

int main() {
  test_empty();
  test_abc();
  test_chunked_update();
  test_million_a();
  return TW_CHECK_RESULT();
}
