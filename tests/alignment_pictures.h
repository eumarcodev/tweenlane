#ifndef TWEENLANE_TESTS_ALIGNMENT_PICTURES_H
#define TWEENLANE_TESTS_ALIGNMENT_PICTURES_H

// The pictures of amf_alignment_test, and the names of its survey cases. Nothing of a GPU in here:
// alignment_survey_test.cpp checks them.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "alignment_judge.h"
#include "tweenlane/tweenlane.h"

namespace tw::align {

using Bytes = std::vector<uint8_t>;  // the planes one after the other, without padding

struct Shape {
  uint32_t format = TW_FORMAT_RGBA8;
  uint32_t width = 640;
  uint32_t height = 360;
  bool nv12() const { return format == TW_FORMAT_NV12; }
  size_t bytes() const {
    const size_t n = static_cast<size_t>(width) * height;
    return nv12() ? n / 2 * 3 : n * 4;
  }
  // The luma, or the green of RGBA (all three colors are the same in these pictures).
  Plane luma(const Bytes& b) const {
    Plane p = {static_cast<int>(width), static_cast<int>(height), {}};
    p.data.resize(static_cast<size_t>(width) * height);
    for (size_t i = 0; i < p.data.size(); ++i) p.data[i] = nv12() ? b[i] : b[i * 4 + 1];
    return p;
  }
};

template <typename F>  // luma(x, y)
Bytes paint(const Shape& s, F&& luma) {
  Bytes out(s.bytes(), 128);
  for (uint32_t y = 0; y < s.height; ++y) {
    for (uint32_t x = 0; x < s.width; ++x) {
      const uint8_t v = luma(static_cast<int>(x), static_cast<int>(y));
      const size_t i = static_cast<size_t>(y) * s.width + x;
      if (s.nv12()) {
        out[i] = v;
      } else {
        out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = v;
        out[i * 4 + 3] = 255;
      }
    }
  }
  return out;
}

inline uint32_t hash_at(int scene, int a, int b) {
  uint32_t n = static_cast<uint32_t>(a) * 73856093u ^ static_cast<uint32_t>(b) * 19349663u ^
               static_cast<uint32_t>(scene) * 83492791u;
  n ^= n >> 13;
  n *= 0x5bd1e995u;
  n ^= n >> 15;
  return n;
}

// Smooth noise: lattice points `cell` pixels apart, interpolated. `low`..`low + range`. `x` and `y` are
// in units of 1/unit of a pixel.
inline int noise(int scene, int x, int y, int low = 0, int range = 255, int cell = 8, int unit = 1) {
  const auto hash = [scene](int a, int b) { return static_cast<int>(hash_at(scene, a, b) & 255u); };
  const int size = cell * unit;
  x += (1 << 20) * unit;
  y += (1 << 20) * unit;
  const int cx = x / size, cy = y / size, fx = x % size, fy = y % size;
  const int top = hash(cx, cy) * (size - fx) + hash(cx + 1, cy) * fx;
  const int bottom = hash(cx, cy + 1) * (size - fx) + hash(cx + 1, cy + 1) * fx;
  return low + (top * (size - fy) + bottom * fy) / (size * size) * range / 255;
}

// Scene 1 is dark and scene 2 is bright, with nothing in common. Both move, in opposite directions.
inline Bytes scene(const Shape& s, int which, uint64_t n) {
  const int t = static_cast<int>(n);
  return paint(s, [&](int x, int y) {
    return static_cast<uint8_t>(which == 1 ? noise(1, x + 8 * t, y, 0, kDarkMax)
                                           : noise(2, x - 8 * t, y, kBrightMin, 255 - kBrightMin));
  });
}

// ---- motion

// What moves. `noise8` is the one of every case that decides something.
enum class Content {
  noise8,  // smooth noise with this many pixels between the lattice points
  noise12,
  noise16,
  noise5,
  blocks,    // hard edges: rectangles of 6 to 40 pixels, one over the other
  gradient,  // only slow waves
  sum,       // of two noises, of 16 and of 5 pixels
};
struct NamedContent {
  std::string_view name;
  Content content;
};
inline constexpr NamedContent kContents[] = {
    {"noise8", Content::noise8}, {"noise12", Content::noise12},   {"noise16", Content::noise16},
    {"noise5", Content::noise5}, {"blocks", Content::blocks},     {"gradient", Content::gradient},
    {"sum", Content::sum},
};

// One rectangle for each cell of 24 pixels, at a random place in it. The one on top is random as well.
inline int block(int x, int y) {
  constexpr int kCell = 24;
  x += 1 << 20;
  y += 1 << 20;
  int level = 125;
  uint32_t top = 0;
  for (int cy = y / kCell - 2; cy <= y / kCell; ++cy) {
    for (int cx = x / kCell - 2; cx <= x / kCell; ++cx) {
      const uint32_t h = hash_at(11, cx, cy), g = hash_at(12, cx, cy);
      const int left = cx * kCell + static_cast<int>(h % 24), width = 6 + static_cast<int>(h / 24 % 35);
      const int above = cy * kCell + static_cast<int>(g % 24), height = 6 + static_cast<int>(g / 24 % 35);
      const bool in = x >= left && x < left + width && y >= above && y < above + height;
      const uint32_t order = hash_at(13, cx, cy);
      if (!in || order < top) continue;
      top = order;
      level = 16 + static_cast<int>(hash_at(14, cx, cy) % 220u);
    }
  }
  return level;
}

// 16 to 235, at a place in units of 1/unit of a pixel. Blocks: only whole pixels.
inline int content_at(Content content, int x, int y, int unit = 1) {
  switch (content) {
    case Content::noise8: return noise(7, x, y, 16, 219, 8, unit);
    case Content::noise12: return noise(7, x, y, 16, 219, 12, unit);
    case Content::noise16: return noise(7, x, y, 16, 219, 16, unit);
    case Content::noise5: return noise(7, x, y, 16, 219, 5, unit);
    case Content::blocks: return block(x / unit, y / unit);
    case Content::gradient: {
      constexpr double kTurn = 6.283185307179586;
      const double u = static_cast<double>(x) / unit, v = static_cast<double>(y) / unit;
      return static_cast<int>(126.0 + 55 * std::sin(kTurn * (u + 0.3 * v) / 157) +
                              54 * std::sin(kTurn * (v - 0.4 * u) / 113));
    }
    case Content::sum:
      return 16 + (noise(7, x, y, 0, 219, 16, unit) + noise(9, x, y, 0, 219, 5, unit)) / 2;
  }
  return 0;
}

inline constexpr uint32_t kStrip = 64;   // rows at the top: flat, with the marker
inline constexpr uint32_t kMarker = 24;  // its side
inline constexpr int kMarkerStep = 8;    // pixels per picture, whatever the displacement of the rest
inline int marker_x(uint64_t n) { return 48 + kMarkerStep * static_cast<int>(n); }

inline Bytes moving(const Shape& s, uint64_t n, int dx, int dy, Content content = Content::noise8) {
  const int t = static_cast<int>(n);
  return paint(s, [&](int x, int y) {
    if (y < static_cast<int>(kStrip)) {
      const int from = marker_x(n);
      const bool in = x >= from && x < from + static_cast<int>(kMarker) && y >= 20 &&
                      y < 20 + static_cast<int>(kMarker);
      return static_cast<uint8_t>(in ? 235 : 60);
    }
    return static_cast<uint8_t>(content_at(content, x - dx * t, y - dy * t));
  });
}

// Where the motion is judged. In a large picture only the middle: the search is slow.
inline Region motion_region(const Shape& s) {
  Region r = {80, static_cast<int>(kStrip) + 64, static_cast<int>(s.width) - 80,
              static_cast<int>(s.height) - 64};
  const int x = std::max(0, (r.right - r.left - 960) / 2), y = std::max(0, (r.bottom - r.top - 444) / 2);
  return {r.left + x, r.top + y, r.right - x, r.bottom - y};
}

// ---- the survey

struct Survey {
  Content content = Content::noise8;
  bool high = false;
  int dx = 0, dy = 0;
  bool hd = false;  // 1920x1080
};

// <content>_<super or high>_<dx>_<dy>, and _1080. A minus is an m. Nothing for any other text.
constexpr std::optional<Survey> parse_survey(std::string_view text) {
  std::string_view part[5];
  size_t parts = 0;
  for (;;) {
    if (parts == std::size(part)) return std::nullopt;
    const size_t end = text.find('_');
    part[parts++] = text.substr(0, end);
    if (end == std::string_view::npos) break;
    text.remove_prefix(end + 1);
  }
  if (parts < 4) return std::nullopt;
  Survey s;
  bool known = false;
  for (const NamedContent& c : kContents) {
    if (c.name != part[0]) continue;
    s.content = c.content;
    known = true;
  }
  if (!known || (part[1] != "super" && part[1] != "high")) return std::nullopt;
  s.high = part[1] == "high";
  for (int i = 0; i < 2; ++i) {
    std::string_view digits = part[2 + i];
    const bool minus = !digits.empty() && digits[0] == 'm';
    if (minus) digits.remove_prefix(1);
    if (digits.empty() || digits.size() > 2 || (digits[0] == '0' && (minus || digits.size() > 1))) {
      return std::nullopt;
    }
    int value = 0;
    for (const char c : digits) {
      if (c < '0' || c > '9') return std::nullopt;
      value = value * 10 + (c - '0');
    }
    (i == 0 ? s.dx : s.dy) = minus ? -value : value;
  }
  if (s.dx == 0 && s.dy == 0) return std::nullopt;
  s.hd = parts == 5;
  if (s.hd && part[4] != "1080") return std::nullopt;
  return s;
}

}  // namespace tw::align

#endif  // TWEENLANE_TESTS_ALIGNMENT_PICTURES_H
