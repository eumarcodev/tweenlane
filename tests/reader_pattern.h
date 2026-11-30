#ifndef TWEENLANE_TESTS_READER_PATTERN_H
#define TWEENLANE_TESTS_READER_PATTERN_H

// The bytes of the test frames, shared by the fake child program and the test: byte j of frame i.
// The first 8 bytes hold the frame index, so a wrong order or a repeated frame is always seen.

#include <cstddef>
#include <cstdint>

inline uint8_t pattern_byte(uint64_t frame, size_t j) {
  if (j < 8) return static_cast<uint8_t>(frame >> (8 * j));
  return static_cast<uint8_t>(frame * 37 + j * 11 + (j >> 8) * 5 + 1);
}

#endif  // TWEENLANE_TESTS_READER_PATTERN_H
