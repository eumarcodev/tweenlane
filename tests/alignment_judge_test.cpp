// The judge of amf_alignment_test, on synthetic pictures. No GPU.

#include "alignment_judge.h"

#include <atomic>
#include <cstdio>

#include "check.h"
#include "gate_rescue.h"

namespace {

using namespace tw::align;

constexpr int kWidth = 240, kHeight = 160;
constexpr Region kRegion = {48, 40, kWidth - 48, kHeight - 40};

// The same smooth noise as in amf_alignment_test, at a place with fractions.
double noise(int scene, double x, double y) {
  const auto hash = [scene](int a, int b) {
    uint32_t n = static_cast<uint32_t>(a) * 73856093u ^ static_cast<uint32_t>(b) * 19349663u ^
                 static_cast<uint32_t>(scene) * 83492791u;
    n ^= n >> 13;
    n *= 0x5bd1e995u;
    n ^= n >> 15;
    return static_cast<double>(n & 255u);
  };
  x = (x + 1024) / 8;
  y = (y + 1024) / 8;
  const int cx = static_cast<int>(x), cy = static_cast<int>(y);
  const double fx = x - cx, fy = y - cy;
  const double top = hash(cx, cy) * (1 - fx) + hash(cx + 1, cy) * fx;
  const double bottom = hash(cx, cy + 1) * (1 - fx) + hash(cx + 1, cy + 1) * fx;
  return 16 + (top * (1 - fy) + bottom * fy) / 255 * 219;
}

template <typename F>
Plane paint(F&& value) {
  Plane p = {kWidth, kHeight, {}};
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) p.data.push_back(static_cast<uint8_t>(value(x, y) + 0.5));
  }
  return p;
}
Plane moved(double x, double y, int scene = 7) {
  return paint([&](int u, int v) { return noise(scene, u - x, v - y); });
}
Plane mix(const Plane& a, const Plane& b, double t) {
  Plane out = a;
  for (size_t i = 0; i < out.data.size(); ++i) {
    out.data[i] = static_cast<uint8_t>(a.data[i] * (1 - t) + b.data[i] * t + 0.5);
  }
  return out;
}

void test_flat() {
  TW_CHECK(judge_flat(40, 40, 40, 48) == Kind::equal_a);
  TW_CHECK(judge_flat(48, 48, 40, 48) == Kind::equal_b);
  for (int v : {43, 44, 45}) TW_CHECK(judge_flat(v, v, 40, 48) == Kind::blend);
  for (int v : {41, 42, 46, 47}) TW_CHECK(judge_flat(v, v, 40, 48) == Kind::between);
  for (int v : {0, 39, 49, 255}) TW_CHECK(judge_flat(v, v, 40, 48) == Kind::outside);
  // One pixel is enough, in either direction, and it does not matter which picture is the brighter.
  TW_CHECK(judge_flat(39, 44, 40, 48) == Kind::outside);
  TW_CHECK(judge_flat(44, 49, 40, 48) == Kind::outside);
  TW_CHECK(judge_flat(44, 49, 48, 40) == Kind::outside);
  TW_CHECK(judge_flat(44, 44, 48, 40) == Kind::blend);
  TW_CHECK(judge_flat(40, 48, 40, 48) == Kind::between);
  TW_CHECK(judge_flat(40, 41, 40, 48) == Kind::between);

  const auto counts = [](std::vector<Kind> kinds) {
    Counts c;
    for (Kind k : kinds) c.add(k);
    return c;
  };
  for (const bool strict : {false, true}) {
    TW_CHECK(!flat_passes({}, strict) && !motion_passes({}, strict));
    TW_CHECK(flat_passes(counts({Kind::blend, Kind::between}), strict));
    TW_CHECK(!flat_passes(counts({Kind::blend, Kind::blend, Kind::outside}), strict));
    TW_CHECK(!motion_passes(counts({Kind::half, Kind::outside}), strict));
    TW_CHECK(motion_passes(counts({Kind::half, Kind::half}), strict));
    for (Kind k : {Kind::equal_a, Kind::equal_b}) {
      TW_CHECK(flat_passes(counts({Kind::blend, k}), strict) == !strict);
    }
    for (Kind k : {Kind::equal_a, Kind::equal_b, Kind::blend, Kind::between}) {
      TW_CHECK(motion_passes(counts({Kind::half, k}), strict) == !strict);
    }
  }
}

void test_shift() {
  const Plane a = moved(0, 0);
  double worst = 0;
  for (const auto& [x, y] : std::vector<std::pair<double, double>>{
           {0, 0}, {4, 0}, {1.5, 0}, {-2.5, 0}, {0.5, 0.5}, {-6, 4}, {3.25, -1.75}, {0, 2.5}}) {
    const Shift s = find_shift(a, moved(x, y), kRegion, 8, 6);
    worst = std::max({worst, std::abs(s.x - x), std::abs(s.y - y)});
    TW_CHECK(s.error < 1.5);
  }
  std::printf("worst error of the estimate: %.3f pixels\n", worst);
  TW_CHECK(worst < 0.1);
  TW_CHECK(find_shift(a, moved(0, 0, 8), kRegion, 8, 6).error > kOtherContent);
}

void test_motion() {
  for (const auto& [dx, dy] : std::vector<std::pair<int, int>>{
           {8, 0}, {3, 0}, {-5, 0}, {5, 3}, {-12, 8}, {16, 0}, {2, 0}, {1, 0}}) {
    const Plane a = moved(0, 0), b = moved(dx, dy);
    const auto judge = [&, x = dx, y = dy](const Plane& out) {
      return judge_motion(a, b, out, kRegion, x, y).kind;
    };
    const auto at = [&, x = dx, y = dy](double t) { return judge(moved(t * x, t * y)); };
    const int length = std::max(std::abs(dx), std::abs(dy));
    TW_CHECK(judge(a) == Kind::equal_a && judge(b) == Kind::equal_b);
    TW_CHECK(judge(mix(a, b, 0.5)) == (length > 2 ? Kind::blend : Kind::half));
    TW_CHECK(at(0.5) == Kind::half);
    TW_CHECK(at(-1) == Kind::outside);   // of the pair before
    TW_CHECK(at(2) == Kind::outside);    // and after
    TW_CHECK(at(-0.5) == Kind::outside && at(1.5) == Kind::outside);
    TW_CHECK(judge(moved(dx / 2.0, dy / 2.0, 8)) == Kind::outside);  // of another scene
    TW_CHECK(judge(paint([](int, int) { return 128.0; })) == Kind::outside);
    // To the side of the way.
    TW_CHECK(judge(moved(dx / 2.0, dy / 2.0 + 2.6)) == Kind::outside);
    // Half of an odd displacement: 0.4 pixels off is half way, 0.7 is not.
    const double off = 0.4 / std::hypot(dx, dy);
    if (length < 3) continue;  // the same picture as B, or as A
    TW_CHECK(at(0.5 + off) == Kind::half && at(0.5 - off) == Kind::half);
    const double more = 1.4 / length;  // half a pixel is not enough in any axis
    TW_CHECK(at(0.5 + more / 2) == Kind::between && at(0.5 - more / 2) == Kind::between);
    // A cross-fade that is not half and half is not a picture on the way.
    if (length >= 8) TW_CHECK(judge(mix(a, b, 0.4)) == Kind::outside);
  }
}

void test_bar() {
  const auto bar = [](double from, double to, double light = 235) {
    Plane p = paint([](int, int) { return 60.0; });
    for (int x = 0; x < kWidth; ++x) {
      const double in = std::clamp(std::min(x + 1.0, to) - std::max<double>(x, from), 0.0, 1.0);
      p.data[static_cast<size_t>(x)] = static_cast<uint8_t>(60 + (light - 60) * in + 0.5);
    }
    return find_bar(p, 0, 147.5);
  };
  TW_CHECK(std::abs(bar(50, 74).middle - 62) < 0.01 && std::abs(bar(50, 74).width - 24) < 0.01);
  TW_CHECK(std::abs(bar(50.5, 74.5).middle - 62.5) < 0.3);
  TW_CHECK(bar_half(bar(50, 74), 62, 24) && bar_half(bar(50, 74), 62.5, 24));
  TW_CHECK(!bar_half(bar(50, 74), 63, 24) && !bar_half(bar(50, 74), 61, 24));
  TW_CHECK(!bar_half(bar(46, 78), 62, 24));       // the width of a cross-fade
  TW_CHECK(!bar_half(bar(50, 74, 120), 62, 24));  // too dark
  Plane two = paint([](int x, int) { return x >= 50 && x < 74 ? 235.0 : 60.0; });
  two.data[100] = 235;
  TW_CHECK(find_bar(two, 0, 147.5).width == 0);
}

void test_scene() {
  Plane dark = paint([](int, int) { return 90.0; }), bright = paint([](int, int) { return 165.0; });
  const auto clean = [](const Plane& p, int scene) { return scene_clean(scene_extreme(p, scene), scene); };
  TW_CHECK(clean(dark, 1) && clean(bright, 2) && !clean(dark, 2) && !clean(bright, 1));
  // One pixel of the other scene, and a trace of 10 % of it.
  TW_CHECK(!clean(mix(dark, bright, 0.1), 1) && !clean(mix(bright, dark, 0.1), 2));
  dark.data.back() = 165;
  bright.data[0] = 90;
  TW_CHECK(!clean(dark, 1) && !clean(bright, 2));
}

void test_pace() {
  // 300 pictures, with a cut at 100: that one and the next are holds.
  std::vector<PacePicture> good(300);
  for (size_t i = 0; i < good.size(); ++i) {
    good[i].cut = i == 100;
    good[i].tween = i != 100 && i != 101;
    good[i].feed_ms = 1;
    good[i].ready_ms = 8;
  }
  const PaceReport r = judge_pace(good);
  TW_CHECK(r.passes && r.tweens == 298 && r.p99_ms == 8 && r.worst_feed_ms == 1 && r.missing == 0);
  const auto with = [&](size_t at, auto&& change) {
    std::vector<PacePicture> p = good;
    change(p[at]);
    return judge_pace(p).passes;
  };
  for (const size_t at : {size_t{100}, size_t{101}, size_t{105}, size_t{110}}) {
    TW_CHECK(with(at, [](PacePicture& p) { p.feed_ms = 10; }));
    TW_CHECK(!with(at, [](PacePicture& p) { p.feed_ms = 10.1; }));
  }
  TW_CHECK(with(99, [](PacePicture& p) { p.feed_ms = 50; }));
  TW_CHECK(with(111, [](PacePicture& p) { p.feed_ms = 50; }));
  TW_CHECK(with(101, [](PacePicture& p) { p.tween = true; p.ready_ms = 8; }));  // it may be a hold
  TW_CHECK(!with(102, [](PacePicture& p) { p.tween = false; }));
  TW_CHECK(!with(0, [](PacePicture& p) { p.tween = false; }));
  TW_CHECK(!with(102, [](PacePicture& p) { p.clean = false; }));
  std::vector<PacePicture> uncut = good;  // a cut is needed
  for (PacePicture& p : uncut) p = {false, true, 1, 8, true};
  TW_CHECK(!judge_pace(uncut).passes && judge_pace(uncut).missing == 0);
  // The 99th percentile of 298 is the third from the top.
  std::vector<PacePicture> slow = good;
  for (size_t i = 0; i < 2; ++i) slow[i].ready_ms = 30;
  TW_CHECK(judge_pace(slow).passes);
  for (size_t i = 2; i < 4; ++i) slow[i].ready_ms = 10.1;
  TW_CHECK(!judge_pace(slow).passes && judge_pace(slow).p99_ms == 10.1);
  TW_CHECK(!judge_pace({}).passes);
  std::vector<PacePicture> few(good.begin() + 50, good.begin() + 150);
  TW_CHECK(!judge_pace(few).passes);
}

void test_pace_pending() {
  // As in the case: the first ten pictures are ready, the others are not. A cut at 100.
  std::vector<PacePicture> good(300);
  for (size_t i = 0; i < good.size(); ++i) {
    good[i].cut = i == 100;
    good[i].tween = i != 100 && i != 101;
    good[i].feed_ms = 1;
    good[i].ready_ms = 8;
    good[i].pending = i >= 10;
  }
  good[5].feed_ms = 40;  // ready: in none of the numbers of the pending ones
  good[10].feed_ms = 13;
  PaceReport r = judge_pace(good);
  TW_CHECK(r.passes && r.pending == 290 && r.first_pending_ms == 13 && r.pending_p99_ms == 1 &&
           r.pending_worst_ms == 1);
  // Of 289 the 99th percentile is the third from the top, and the first one is not among them.
  for (size_t i = 20; i < 22; ++i) good[i].feed_ms = 6;
  r = judge_pace(good);
  TW_CHECK(r.passes && r.pending_worst_ms == 6 && r.pending_p99_ms == 1);
  good[22].feed_ms = 5;
  r = judge_pace(good);
  TW_CHECK(r.passes && r.pending_worst_ms == 6 && r.pending_p99_ms == 5 && r.worst_feed_ms == 1);

  // The first pending picture near the cut: left out of what decides. The second one is not.
  for (const size_t first : {size_t{100}, size_t{101}, size_t{109}}) {
    std::vector<PacePicture> p = good;
    for (size_t i = 0; i < p.size(); ++i) p[i].pending = i >= first;
    p[first].feed_ms = 13;
    r = judge_pace(p);
    TW_CHECK(r.passes && r.first_pending_ms == 13 && r.worst_feed_ms == 1 && r.pending_worst_ms == 1);
    p[first + 1].feed_ms = 10;
    TW_CHECK(judge_pace(p).passes);
    p[first + 1].feed_ms = 10.1;
    r = judge_pace(p);
    TW_CHECK(!r.passes && r.worst_feed_ms == 10.1 && r.pending_worst_ms == 10.1);
    // Nor is one that is ready.
    p[first].pending = p[first + 1].pending = false;
    r = judge_pace(p);
    TW_CHECK(!r.passes && r.worst_feed_ms == 13);
  }
  // Only its tw_feed is left out: not its tween, nor its picture, nor when it was ready.
  std::vector<PacePicture> p = good;
  p[10].tween = false;
  TW_CHECK(!judge_pace(p).passes && judge_pace(p).missing == 1);
  p = good;
  p[10].clean = false;
  TW_CHECK(!judge_pace(p).passes && judge_pace(p).dirty == 1);
  p = good;
  for (size_t i = 10; i < 13; ++i) p[i].ready_ms = 10.1;
  TW_CHECK(!judge_pace(p).passes && judge_pace(p).p99_ms == 10.1);
  // Far from a cut a slow tw_feed is printed, and decides nothing.
  p = good;
  p[200].feed_ms = 50;
  TW_CHECK(judge_pace(p).passes && judge_pace(p).pending_worst_ms == 50);
  for (PacePicture& x : p) x.pending = false;
  r = judge_pace(p);
  TW_CHECK(r.passes && r.pending == 0 && r.first_pending_ms == 0 && r.pending_p99_ms == 0 &&
           r.pending_worst_ms == 0);
}

void test_late_open() {
  std::atomic<int> opened = 0;
  const auto open = [&] { ++opened; };
  {
    tw::LateOpen gate(open, 2, 5000);
    Sleep(20);
    TW_CHECK(opened == 0);  // not before returned()
    gate.returned();
    TW_CHECK(gate.join() >= 2 && opened == 1);
  }
  TW_CHECK(opened == 1);
  {
    tw::LateOpen gate(open, 0, 20);  // the safety end
    TW_CHECK(gate.join() < 0 && opened == 2);
  }
  const ULONGLONG start = GetTickCount64();
  { tw::LateOpen gate(open, 2, 5000); }  // out of scope, as after an exception: not only at the safety end
  TW_CHECK(opened == 3 && GetTickCount64() - start < 4000);
  {
    tw::LateOpen gate(open, 2, 5000);
    gate.returned();
  }
  TW_CHECK(opened == 4);
}

}  // namespace

int main() {
  test_flat();
  test_shift();
  test_motion();
  test_bar();
  test_scene();
  test_pace();
  test_pace_pending();
  test_late_open();
  return TW_CHECK_RESULT();
}
