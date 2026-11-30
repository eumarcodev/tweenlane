// What the survey of amf_alignment_test relies on: its pictures, and how sure the estimate of a shift is
// on each kind of content. No FRC and no GPU.
// usage: alignment_survey_test pictures, or the name of a content

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "alignment_pictures.h"
#include "check.h"

namespace {

using namespace tw::align;

// ---- the pictures of the cases that decide something, as they were before the content was a parameter

int old_noise(int scene, int x, int y, int low = 0, int range = 255) {
  const auto hash = [scene](int a, int b) {
    uint32_t n = static_cast<uint32_t>(a) * 73856093u ^ static_cast<uint32_t>(b) * 19349663u ^
                 static_cast<uint32_t>(scene) * 83492791u;
    n ^= n >> 13;
    n *= 0x5bd1e995u;
    n ^= n >> 15;
    return static_cast<int>(n & 255u);
  };
  x += 1 << 20;
  y += 1 << 20;
  const int cx = x >> 3, cy = y >> 3, fx = x & 7, fy = y & 7;
  const int top = hash(cx, cy) * (8 - fx) + hash(cx + 1, cy) * fx;
  const int bottom = hash(cx, cy + 1) * (8 - fx) + hash(cx + 1, cy + 1) * fx;
  return low + (top * (8 - fy) + bottom * fy) / 64 * range / 255;
}

template <typename F>
Bytes old_paint(bool nv12, uint32_t width, uint32_t height, F&& luma) {
  const size_t pixels = static_cast<size_t>(width) * height;
  Bytes out(nv12 ? pixels / 2 * 3 : pixels * 4, 128);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const uint8_t v = luma(static_cast<int>(x), static_cast<int>(y));
      const size_t i = static_cast<size_t>(y) * width + x;
      if (nv12) {
        out[i] = v;
      } else {
        out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = v;
        out[i * 4 + 3] = 255;
      }
    }
  }
  return out;
}

Bytes old_scene(const Shape& s, int which, uint64_t n) {
  const int t = static_cast<int>(n);
  return old_paint(s.format == TW_FORMAT_NV12, s.width, s.height, [&](int x, int y) {
    return static_cast<uint8_t>(which == 1 ? old_noise(1, x + 8 * t, y, 0, 90)
                                           : old_noise(2, x - 8 * t, y, 165, 90));
  });
}

Bytes old_moving(const Shape& s, uint64_t n, int dx, int dy) {
  const int t = static_cast<int>(n);
  return old_paint(s.format == TW_FORMAT_NV12, s.width, s.height, [&](int x, int y) {
    if (y < 64) {
      const int from = 48 + 8 * t;
      const bool in = x >= from && x < from + 24 && y >= 20 && y < 20 + 24;
      return static_cast<uint8_t>(in ? 235 : 60);
    }
    return static_cast<uint8_t>(old_noise(7, x - dx * t, y - dy * t, 16, 219));
  });
}

void test_same_bytes() {
  Shape shapes[4];
  shapes[1].format = shapes[3].format = TW_FORMAT_NV12;
  shapes[2].width = shapes[3].width = 1920;  // the column and the row of a lattice point may be any
  shapes[2].height = shapes[3].height = 1080;
  for (const Shape& s : shapes) {
    for (const uint64_t n : {0, 1, 9, 22}) {
      for (const int which : {1, 2}) TW_CHECK(scene(s, which, n) == old_scene(s, which, n));
      // Every displacement of the motion cases.
      for (const auto& [dx, dy] : std::vector<std::pair<int, int>>{
               {8, 0}, {4, 0}, {16, 0}, {32, 0}, {-12, 8}, {2, 0}, {6, 0}, {-6, 0}, {10, 0}, {3, 0},
               {-5, 0}, {7, 3}}) {
        if (s.width > 640 && dx != -12) continue;
        TW_CHECK(moving(s, n, dx, dy) == old_moving(s, n, dx, dy));
      }
    }
  }
  const Shape s;
  const Region r = motion_region(s);
  TW_CHECK(r.left == 80 && r.top == 128 && r.right == 560 && r.bottom == 296);
  const Region large = motion_region(shapes[2]);
  TW_CHECK(large.left == 480 && large.top == 350 && large.right == 1440 && large.bottom == 794);
}

// ---- the contents

void test_contents() {
  const Shape s;
  for (const NamedContent& c : kContents) {
    const Bytes a = moving(s, 2, 6, 0, c.content);
    const Plane p = s.luma(a);
    int low = 255, high = 0, steps = 0, large = 0;
    for (int y = 64; y < p.height; ++y) {
      for (int x = 0; x < p.width; ++x) {
        low = std::min(low, p.at(x, y));
        high = std::max(high, p.at(x, y));
        // It moves by whole pixels without a change, also below 0.
        if (x >= 12) TW_CHECK(p.at(x, y) == content_at(c.content, x - 12, y));
        if (x > 0) {
          const int step = std::abs(p.at(x, y) - p.at(x - 1, y));
          steps += step > 0 ? 1 : 0;
          large = std::max(large, step);
        }
      }
    }
    std::printf("%-8s levels %d to %d, largest step %d\n", std::string(c.name).c_str(), low, high, large);
    TW_CHECK(low >= 16 && high <= 235 && high - low > 100 && steps > 1000);
    TW_CHECK((large > 100) == (c.content == Content::blocks));
    TW_CHECK((large <= 8) == (c.content == Content::gradient));
    for (const NamedContent& other : kContents) {
      TW_CHECK((moving(s, 2, 6, 0, other.content) == a) == (other.content == c.content));
    }
    // The strip and the marker are the same for all of them.
    const Bytes first = moving(s, 2, 6, 0);
    const auto strip = static_cast<std::ptrdiff_t>(s.width) * 64 * 4;
    TW_CHECK(std::equal(a.begin(), a.begin() + strip, first.begin()));
    const Shape nv = {TW_FORMAT_NV12, 640, 360};
    TW_CHECK(nv.luma(moving(nv, 2, 6, 0, c.content)).data == p.data);
  }
}

void test_names() {
  const auto is = [](std::string_view text, Content content, bool high, int dx, int dy, bool hd) {
    const std::optional<Survey> s = parse_survey(text);
    return s && s->content == content && s->high == high && s->dx == dx && s->dy == dy && s->hd == hd;
  };
  TW_CHECK(is("noise8_super_6_0", Content::noise8, false, 6, 0, false));
  TW_CHECK(is("noise12_high_m6_0", Content::noise12, true, -6, 0, false));
  TW_CHECK(is("noise16_super_0_6", Content::noise16, false, 0, 6, false));
  TW_CHECK(is("noise5_super_12_m10", Content::noise5, false, 12, -10, false));
  TW_CHECK(is("blocks_super_6_2", Content::blocks, false, 6, 2, false));
  TW_CHECK(is("gradient_high_1_0", Content::gradient, true, 1, 0, false));
  TW_CHECK(is("sum_super_7_0_1080", Content::sum, false, 7, 0, true));
  for (const char* bad : {"", "noise8", "noise8_super", "noise8_super_6", "noise9_super_6_0", "noise8_low_6_0",
                          "noise8_super_6_0_", "noise8_super_6_0_720", "noise8_super_6_0_1080_x",
                          "noise8_super_0_0", "noise8_super_06_0", "noise8_super_m0_6", "noise8_super_m_0",
                          "noise8_super_-6_0", "noise8_super_100_0", "noise8_super_6x_0", "_super_6_0",
                          "noise8_super__0", "survey_noise8_super_6_0"}) {
    TW_CHECK(!parse_survey(bad));
  }
}

void test_stats() {
  Motion half, off, late;
  half.from_a = {3, 0, 0.5};
  half.from_b = {-3, 0, 1.5};
  off.from_a = {2, 0.4, 2};
  off.from_b = {-4, 0.2, 5};
  SurveyStats s;
  s.add(half, 6, 0, true);
  s.add(off, 6, 0, false);
  TW_CHECK(s.outputs == 2 && s.half == 1 && s.marker_half == 1);
  const auto near_to = [](double a, double b) { return std::abs(a - b) < 1e-9; };
  TW_CHECK(near_to(s.from_a().x, 2.5) && near_to(s.from_a().y, 0.2) && near_to(s.from_a().error, 1.25));
  TW_CHECK(near_to(s.from_b().x, -3.5) && near_to(s.from_b().y, 0.1) && near_to(s.from_b().error, 3.25));
  TW_CHECK(near_to(s.worst_error, 5));
  // Each of the four numbers alone puts it off.
  for (int i = 0; i < 4; ++i) {
    late = half;
    (i == 0 ? late.from_a.x : i == 1 ? late.from_a.y : i == 2 ? late.from_b.x : late.from_b.y) += 0.6;
    TW_CHECK(half_way(half, 6, 0) && !half_way(late, 6, 0));
  }
  TW_CHECK(SurveyStats().from_a().error == 0);  // nothing to divide by
}

// ---- the estimate

constexpr int kUnit = 16;

// The content at `x`, `y` sixteenths of a pixel. An edge of a block covers a part of a pixel.
double level(Content c, int x, int y) {
  if (c != Content::blocks) return content_at(c, x, y, kUnit);
  const int px = static_cast<int>(std::floor(static_cast<double>(x) / kUnit));
  const int py = static_cast<int>(std::floor(static_cast<double>(y) / kUnit));
  const double fx = static_cast<double>(x) / kUnit - px, fy = static_cast<double>(y) / kUnit - py;
  return (block(px, py) * (1 - fx) + block(px + 1, py) * fx) * (1 - fy) +
         (block(px, py + 1) * (1 - fx) + block(px + 1, py + 1) * fx) * fy;
}

// As moving() draws it, at a place with fractions. `soft`: after a blur of 3x3 and an error of up to 6
// levels, which is worse than what an interpolator leaves.
Plane at(Content c, double x, double y, bool soft = false) {
  const int sx = static_cast<int>(std::lround(x * kUnit)), sy = static_cast<int>(std::lround(y * kUnit));
  Plane p = {640, 360, {}};
  p.data.resize(640 * 360, 60);
  for (int v = static_cast<int>(kStrip); v < p.height; ++v) {
    for (int u = 0; u < p.width; ++u) {
      p.data[static_cast<size_t>(v) * 640 + u] = static_cast<uint8_t>(level(c, u * kUnit - sx, v * kUnit - sy));
    }
  }
  if (!soft) return p;
  Plane out = p;
  for (int v = 65; v < p.height - 1; ++v) {
    for (int u = 1; u < p.width - 1; ++u) {
      int sum = 0;
      for (int i = 0; i < 9; ++i) sum += p.at(u + i % 3 - 1, v + i / 3 - 1);
      const int error = static_cast<int>(hash_at(99, u, v) % 13u) - 6;
      out.data[static_cast<size_t>(v) * 640 + u] = static_cast<uint8_t>(std::clamp(sum / 9 + error, 0, 255));
    }
  }
  return out;
}

double off(const Shift& s, double x, double y) { return std::max(std::abs(s.x - x), std::abs(s.y - y)); }

const Region kWhere = motion_region(Shape());
// The pair of the hardware cases: the pictures 2 and 3.
Plane first(Content c, int dx, int dy) { return Shape().luma(moving({}, 2, dx, dy, c)); }
Plane second(Content c, int dx, int dy) { return Shape().luma(moving({}, 3, dx, dy, c)); }

// The true picture half way, of every displacement of the survey, and of the same displacement the pictures
// at other places of the way.
void test_estimate(const NamedContent& c) {
  double worst = 0, worst_soft = 0, worst_place = 0;
  for (const auto& [dx, dy] : std::vector<std::pair<int, int>>{
           {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}, {6, 0}, {7, 0}, {8, 0}, {9, 0}, {10, 0}, {12, 0}, {14, 0},
           {-6, 0}, {6, 6}, {0, 6}, {6, 2}}) {
    const Plane a = first(c.content, dx, dy), b = second(c.content, dx, dy);
    for (const bool soft : {false, true}) {
      const Plane out = at(c.content, 2.5 * dx, 2.5 * dy, soft);
      const Motion m = judge_motion(a, b, out, kWhere, dx, dy);
      const double e = std::max(off(m.from_a, dx / 2.0, dy / 2.0), off(m.from_b, -dx / 2.0, -dy / 2.0));
      (soft ? worst_soft : worst) = std::max(soft ? worst_soft : worst, e);
      TW_CHECK(half_way(m, dx, dy));
    }
    if (std::max(std::abs(dx), std::abs(dy)) != 6 || (dx != 0 && dy != 0)) continue;
    for (const double t : {0.25, 1.0, 1.5, 2.0, 2.375, 2.625, 3.0, 3.375, 3.625, 4.0, 5.0}) {
      const double x = t * dx / 6, y = t * dy / 6;
      const Motion m = judge_motion(a, b, at(c.content, 2 * dx + x, 2 * dy + y), kWhere, dx, dy);
      const double e = std::max(off(m.from_a, x, y), off(m.from_b, x - dx, y - dy));
      worst_place = std::max(worst_place, e);
      TW_CHECK(e <= kHalfWithin);
      TW_CHECK(half_way(m, dx, dy) == (std::abs(t - 3) < 0.5));
    }
  }
  std::printf("%-8s worst error of the estimate: half way %.3f, soft %.3f, other places %.3f\n",
              std::string(c.name).c_str(), worst, worst_soft, worst_place);
  TW_CHECK(worst <= kHalfWithin && worst_soft <= kHalfWithin && worst_place <= kHalfWithin);
}

// How much worse the second best place is, with three lattice periods of the 8 pixel noise in view, for the
// true picture half way of a displacement of 6.
void test_ambiguity(const NamedContent& c) {
  const Plane a = first(c.content, 6, 0), out = at(c.content, 15, 0);
  const double best = shift_error(a, out, kWhere, 3, 0);
  double far_error = 1e9;
  int far_x = 0, far_y = 0;
  for (int y = -12; y <= 12; ++y) {
    for (int x = -24; x <= 24; ++x) {
      if (std::abs(x - 3) <= 4 && std::abs(y) <= 4) continue;  // the slope of the peak itself
      const double e = shift_error(a, out, kWhere, x, y);
      if (e < far_error) far_error = e, far_x = x, far_y = y;
    }
  }
  const double two = shift_error(a, out, kWhere, 2, 0), four = shift_error(a, out, kWhere, 4, 0);
  std::printf("%-8s of 6, mean difference at 3: %.2f, at 2: %.2f, at 4: %.2f; best away from it %.2f at "
              "(%d,%d)\n",
              std::string(c.name).c_str(), best, two, four, far_error, far_x, far_y);
  TW_CHECK(off(find_shift(a, out, kWhere, 24, 12), 3, 0) <= kHalfWithin);
  // One pixel more or less is told apart, and so is every other place.
  TW_CHECK(best < 1 && two > best + 1 && four > best + 1 && far_error > best + 4);
}

// A cross-fade is a picture of no motion at all. Where the content is smooth against the displacement its
// estimate is a place on the way, as if it had moved: only the mean difference gives it away.
void test_fade(const NamedContent& c) {
  const Plane a = first(c.content, 6, 0), b = second(c.content, 6, 0);
  for (const double t : {0.25, 1.0 / 3, 0.5}) {
    Plane out = a;
    for (size_t i = 0; i < out.data.size(); ++i) {
      out.data[i] = static_cast<uint8_t>(a.data[i] * (1 - t) + b.data[i] * t + 0.5);
    }
    const Motion m = judge_motion(a, b, out, kWhere, 6, 0);
    std::printf("%-8s cross-fade with %.2f of B: (%.2f,%.2f) from A, (%.2f,%.2f) from B, mean difference %.1f "
                "and %.1f%s\n",
                std::string(c.name).c_str(), t, m.from_a.x, m.from_a.y, m.from_b.x, m.from_b.y, m.from_a.error,
                m.from_b.error, half_way(m, 6, 0) ? "; half way by place" : "");
    // This is what the survey has to live with: a third of B looks like 2 pixels, and half of it like the
    // middle. The mean difference is far from what a moved picture has, and from what FRC was seen to have.
    if (c.content == Content::noise8) {
      TW_CHECK(off(m.from_a, 6 * t, 0) < 0.6 && off(m.from_b, 6 * t - 6, 0) < 0.6);
      TW_CHECK(m.from_a.error > 5 && m.from_b.error > 5);
      TW_CHECK(m.kind != Kind::half);
    }
    // Not that of the same place, moved.
    const Plane still = at(c.content, 12 + 6 * t, 0);
    const Motion true_one = judge_motion(a, b, still, kWhere, 6, 0);
    TW_CHECK(std::max(true_one.from_a.error, true_one.from_b.error) < 2);
    if (c.content != Content::gradient) {
      TW_CHECK(std::max(m.from_a.error, m.from_b.error) >
               2 * std::max(true_one.from_a.error, true_one.from_b.error));
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::string_view what = argc == 2 ? argv[1] : "";
  if (what == "pictures") {
    test_same_bytes();
    test_contents();
    test_names();
    test_stats();
    return TW_CHECK_RESULT();
  }
  for (const NamedContent& c : kContents) {
    if (c.name != what) continue;
    test_estimate(c);
    test_ambiguity(c);
    test_fade(c);
    return TW_CHECK_RESULT();
  }
  return 2;
}
