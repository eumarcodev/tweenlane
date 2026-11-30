#ifndef TWEENLANE_TESTS_ALIGNMENT_JUDGE_H
#define TWEENLANE_TESTS_ALIGNMENT_JUDGE_H

// How amf_alignment_test judges an output: which pictures does it come from? Nothing of a GPU in here:
// alignment_judge_test.cpp checks it on synthetic pictures.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

namespace tw::align {

// One 8-bit plane, without padding.
struct Plane {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> data;
  int at(int x, int y) const {
    return data[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
  }
};

enum class Kind {
  equal_a,
  equal_b,
  blend,    // of A and B where they are
  half,     // the content is half way (motion only)
  between,  // of the pair, and none of the others
  outside,  // content that is not from the pair
};

struct Counts {
  int outputs = 0, equal_a = 0, equal_b = 0, blend = 0, half = 0, between = 0, outside = 0;
  void add(Kind kind) {
    ++outputs;
    switch (kind) {
      case Kind::equal_a: ++equal_a; break;
      case Kind::equal_b: ++equal_b; break;
      case Kind::blend: ++blend; break;
      case Kind::half: ++half; break;
      case Kind::between: ++between; break;
      case Kind::outside: ++outside; break;
    }
  }
};

// Flat pictures: every pixel of the output is `low` to `high`, and those of the pair are `a` and `b`.
inline Kind judge_flat(int low, int high, int a, int b) {
  const int first = std::min(a, b), last = std::max(a, b);
  if (low < first || high > last) return Kind::outside;
  if (low == a && high == a) return Kind::equal_a;
  if (low == b && high == b) return Kind::equal_b;
  if (std::abs(2 * low - a - b) <= 2 && std::abs(2 * high - a - b) <= 2) return Kind::blend;
  return Kind::between;
}

// Every pixel strictly between. `strict` is the criterion of the plan. Without it (the fallback of
// FRC is off: AMD documents that it then repeats a picture at low confidence) only content from
// outside the pair is wrong.
inline bool flat_passes(const Counts& c, bool strict) {
  return c.outputs > 0 && c.outside == 0 && (!strict || c.equal_a + c.equal_b == 0);
}

// ---- motion

struct Region {
  int left = 0, top = 0, right = 0, bottom = 0;  // of `to`; right and bottom are not in it
};

struct Shift {
  double x = 0, y = 0;
  double error = 1e9;  // mean absolute difference per pixel, after the shift
};

inline double sample(const Plane& p, double x, double y) {
  const double left = std::floor(x), top = std::floor(y);
  const int x0 = std::clamp(static_cast<int>(left), 0, p.width - 1);
  const int y0 = std::clamp(static_cast<int>(top), 0, p.height - 1);
  const int x1 = std::min(x0 + 1, p.width - 1), y1 = std::min(y0 + 1, p.height - 1);
  const double fx = x - left, fy = y - top;
  const double up = p.at(x0, y0) * (1 - fx) + p.at(x1, y0) * fx;
  const double down = p.at(x0, y1) * (1 - fx) + p.at(x1, y1) * fx;
  return up * (1 - fy) + down * fy;
}

inline double shift_error(const Plane& from, const Plane& to, const Region& r, double x, double y) {
  double sum = 0;
  int count = 0;
  for (int v = r.top; v < r.bottom; v += 3) {
    for (int u = r.left; u < r.right; u += 3, ++count) {
      sum += std::abs(to.at(u, v) - sample(from, u - x, v - y));
    }
  }
  return count > 0 ? sum / count : 1e9;
}

// The displacement of `to` against `from`, with fractions of a pixel: an exact search over whole
// pixels, then Gauss-Newton on the squared difference. It never moves more than 1.5 pixels from the
// best whole one.
inline Shift find_shift(const Plane& from, const Plane& to, const Region& r, int range_x,
                        int range_y) {
  Shift best;
  for (int y = -range_y; y <= range_y; ++y) {
    for (int x = -range_x; x <= range_x; ++x) {
      const double error = shift_error(from, to, r, x, y);
      if (error < best.error) best = {static_cast<double>(x), static_cast<double>(y), error};
    }
  }
  Shift now = best;
  for (int i = 0; i < 12; ++i) {
    double xx = 0, xy = 0, yy = 0, xd = 0, yd = 0;
    for (int v = r.top; v < r.bottom; v += 3) {
      for (int u = r.left; u < r.right; u += 3) {
        const double px = u - now.x, py = v - now.y;
        const double gx = (sample(from, px + 1, py) - sample(from, px - 1, py)) / 2;
        const double gy = (sample(from, px, py + 1) - sample(from, px, py - 1)) / 2;
        const double d = to.at(u, v) - sample(from, px, py);
        xx += gx * gx;
        xy += gx * gy;
        yy += gy * gy;
        xd += gx * d;
        yd += gy * d;
      }
    }
    const double det = xx * yy - xy * xy;
    if (det < 1e-6 * xx * yy || det <= 0) break;
    const double step_x = (yy * xd - xy * yd) / det, step_y = (xx * yd - xy * xd) / det;
    // A larger shift moves the content to the right: to(u) = from(u - shift).
    now.x -= step_x;
    now.y -= step_y;
    if (std::abs(now.x - best.x) > 1.5 || std::abs(now.y - best.y) > 1.5) break;
    now.error = shift_error(from, to, r, now.x, now.y);
    if (now.error < best.error) best = now;
    if (std::abs(step_x) + std::abs(step_y) < 0.002) break;
  }
  return best;
}

constexpr double kHalfWithin = 0.5;   // pixels
constexpr double kSamePicture = 1.0;  // mean absolute difference of two equal pictures
constexpr double kOtherContent = 12;  // and above this, of two that have nothing in common

struct Motion {
  Kind kind = Kind::outside;
  Shift from_a, from_b;
};

// B is A moved by (dx, dy). The place only: a cross-fade may be there as well.
inline bool half_way(const Motion& m, int dx, int dy) {
  const auto near_to = [](double value, double wanted) {
    return std::abs(value - wanted) <= kHalfWithin;
  };
  return near_to(m.from_a.x, dx / 2.0) && near_to(m.from_a.y, dy / 2.0) &&
         near_to(m.from_b.x, -dx / 2.0) && near_to(m.from_b.y, -dy / 2.0);
}

// B is A moved by (dx, dy).
inline Motion judge_motion(const Plane& a, const Plane& b, const Plane& out, const Region& r, int dx,
                           int dy) {
  Motion m;
  m.from_a = find_shift(a, out, r, std::abs(dx) + 2, std::abs(dy) + 2);
  m.from_b = find_shift(b, out, r, std::abs(dx) + 2, std::abs(dy) + 2);
  double to_a = 0, to_b = 0, to_blend = 0;
  int count = 0;
  for (int y = r.top; y < r.bottom; y += 3) {
    for (int x = r.left; x < r.right; x += 3, ++count) {
      const int v = out.at(x, y);
      to_a += std::abs(v - a.at(x, y));
      to_b += std::abs(v - b.at(x, y));
      to_blend += std::abs(2 * v - a.at(x, y) - b.at(x, y)) / 2.0;
    }
  }
  const double same = kSamePicture * count;
  if (to_a <= same) return m.kind = Kind::equal_a, m;
  if (to_b <= same) return m.kind = Kind::equal_b, m;
  const auto near_to = [](double value, double wanted) {
    return std::abs(value - wanted) <= kHalfWithin;
  };
  const bool half = half_way(m, dx, dy);
  // After one or two pixels a blend is the same as a picture half way, and counts as that.
  const double error = std::max(m.from_a.error, m.from_b.error);
  if (to_blend <= same && !(half && error <= 1.5 * kSamePicture)) return m.kind = Kind::blend, m;
  if (error > kOtherContent) return m;
  if (half) {
    m.kind = Kind::half;
    return m;
  }
  // Somewhere else on the way from A to B, and both estimates say the same.
  const double length = static_cast<double>(dx) * dx + static_cast<double>(dy) * dy;
  const double t = (m.from_a.x * dx + m.from_a.y * dy) / length;
  if (t > 0 && t < 1 && near_to(m.from_a.x, t * dx) && near_to(m.from_a.y, t * dy) &&
      near_to(m.from_b.x, (t - 1) * dx) && near_to(m.from_b.y, (t - 1) * dy)) {
    m.kind = Kind::between;
  }
  return m;
}

inline bool motion_passes(const Counts& c, bool strict) {
  return c.outputs > 0 && c.outside == 0 && (!strict || c.half == c.outputs);
}

// The numbers of a survey case. They decide nothing.
struct SurveyStats {
  int outputs = 0, half = 0, marker_half = 0;
  double worst_error = 0;
  Shift sum_a = {0, 0, 0}, sum_b = {0, 0, 0};
  void add(const Motion& m, int dx, int dy, bool marker) {
    ++outputs;
    half += half_way(m, dx, dy) ? 1 : 0;
    marker_half += marker ? 1 : 0;
    worst_error = std::max({worst_error, m.from_a.error, m.from_b.error});
    sum(sum_a, m.from_a);
    sum(sum_b, m.from_b);
  }
  Shift from_a() const { return mean(sum_a); }
  Shift from_b() const { return mean(sum_b); }

 private:
  static void sum(Shift& to, const Shift& s) {
    to.x += s.x;
    to.y += s.y;
    to.error += s.error;
  }
  Shift mean(const Shift& s) const {
    const double n = std::max(outputs, 1);
    return {s.x / n, s.y / n, s.error / n};
  }
};

// The bright bar in one row: where its middle is, and how wide it is, at the level half way between
// the dark and the bright one. Width 0: there is none, or more than one.
struct Bar {
  double middle = 0, width = 0;
};
inline Bar find_bar(const Plane& p, int row, double level) {
  std::vector<double> edges;
  for (int x = 1; x < p.width; ++x) {
    const double before = p.at(x - 1, row), here = p.at(x, row);
    if ((before < level) != (here < level)) {
      edges.push_back(x - 1 + (level - before) / (here - before));
    }
  }
  if (edges.size() != 2) return {};
  // In pixels of the edges, not of the centers: a bar of the pixels 10 to 19 is 10 to 20.
  return {(edges[0] + edges[1]) / 2 + 0.5, edges[1] - edges[0]};
}
inline bool bar_half(const Bar& bar, double middle, double width) {
  return std::abs(bar.middle - middle) <= kHalfWithin && std::abs(bar.width - width) <= 2;
}

// ---- the cut

// Scene 1 is at most kDarkMax and scene 2 at least kBrightMin, with nothing in common: a trace of the
// other one shows at once. Not one pixel may have it.
constexpr int kDarkMax = 90, kBrightMin = 165;
constexpr int kSceneTolerance = 5;
inline int scene_extreme(const Plane& p, int scene) {
  const auto [low, high] = std::minmax_element(p.data.begin(), p.data.end());
  return scene == 2 ? *low : *high;
}
inline bool scene_clean(int extreme, int scene) {
  return scene == 2 ? extreme >= kBrightMin - kSceneTolerance
                    : extreme <= kDarkMax + kSceneTolerance;
}

// ---- the pace

struct PacePicture {
  bool cut = false;      // the first picture after a cut: never a tween
  bool tween = false;
  double feed_ms = 0;    // the call of tw_feed
  double ready_ms = 0;   // from that call to the end of the work of the picture; only with a tween
  bool clean = true;     // no pixel of the old scene
  bool pending = false;  // not ready when tw_feed returned
};
struct PaceReport {
  int tweens = 0;
  int missing = 0;  // holds that are neither the cut nor the pair after it
  int dirty = 0;
  double p99_ms = 0;
  double worst_feed_ms = 0;  // from a cut until 10 pictures after it, without the first pending picture
  // tw_feed of the pending pictures. The first one is apart: it may pay for something once.
  int pending = 0;
  double first_pending_ms = 0;
  double pending_p99_ms = 0;
  double pending_worst_ms = 0;
  bool passes = false;
};
constexpr double kPaceLimitMs = 10;
constexpr int kAfterCut = 10;
constexpr int kEnoughTweens = 100;  // below this there is no 99th percentile

// Nearest rank, as in bench_stats.h. 0 for nothing.
inline double p99(std::vector<double> values) {
  if (values.empty()) return 0;
  std::sort(values.begin(), values.end());
  return values[(values.size() * 99 + 99) / 100 - 1];
}

inline PaceReport judge_pace(const std::vector<PacePicture>& pictures) {
  PaceReport r;
  std::vector<double> ready, pending;
  int since_cut = kAfterCut + 1;
  int cuts = 0;
  for (const PacePicture& p : pictures) {
    since_cut = p.cut ? 0 : since_cut + 1;
    cuts += p.cut ? 1 : 0;
    const bool first_pending = p.pending && r.pending == 0;
    if (p.pending) ++r.pending;
    if (first_pending) {
      r.first_pending_ms = p.feed_ms;
    } else if (p.pending) {
      pending.push_back(p.feed_ms);
      r.pending_worst_ms = std::max(r.pending_worst_ms, p.feed_ms);
    }
    if (since_cut <= kAfterCut && !first_pending) r.worst_feed_ms = std::max(r.worst_feed_ms, p.feed_ms);
    if (!p.clean) ++r.dirty;
    if (p.tween) {
      ready.push_back(p.ready_ms);
    } else if (since_cut > 1) {
      ++r.missing;
    }
  }
  r.tweens = static_cast<int>(ready.size());
  r.p99_ms = p99(ready);
  r.pending_p99_ms = p99(pending);
  r.passes = r.tweens >= kEnoughTweens && cuts > 0 && r.missing == 0 && r.dirty == 0 &&
             r.p99_ms <= kPaceLimitMs && r.worst_feed_ms <= kPaceLimitMs;
  return r;
}

}  // namespace tw::align

#endif  // TWEENLANE_TESTS_ALIGNMENT_JUDGE_H
