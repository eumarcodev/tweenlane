// Tests of the deterministic synthetic video generator (tools/tw-bench/synth.*).
// Usage: synth_test <path to tw-synth.exe>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "check.h"
#include "win_process.h"
#include "synth.h"
#include "synth_sha256.h"

namespace {

using tw::synth::Config;
using tw::synth::Generator;
using tw::synth::Scene;

constexpr Scene kScenes[] = {Scene::Motion, Scene::Occlusion, Scene::Hud, Scene::Cut,
                             Scene::Transparency};

Config make_config(Scene scene, int w = 320, int h = 180, int fps = 60, std::int64_t frames = 36,
                   std::int64_t speed = 960) {
  Config c;
  c.scene = scene;
  c.width = w;
  c.height = h;
  c.fps = fps;
  c.frames = frames;
  c.speed = speed;
  return c;
}

using Frame = std::vector<std::uint8_t>;

Frame render(const Generator& gen, std::int64_t k, int threads = 1) {
  Frame f(gen.frame_bytes(), 0xCD);  // 0xCD: a pixel the generator forgot to write would show
  gen.render(k, f.data(), threads);
  return f;
}

std::string hash_clip(const Config& cfg, int threads) {
  const Generator gen(cfg);
  tw::synth::Sha256 sha;
  Frame f(gen.frame_bytes());
  for (std::int64_t k = 0; k < cfg.frames; ++k) {
    gen.render(k, f.data(), threads);
    sha.update(f.data(), f.size());
  }
  return sha.finish_hex();
}

double mean_abs_diff(const Frame& a, const Frame& b) {
  std::uint64_t sum = 0;
  std::uint64_t n = 0;
  for (std::size_t i = 0; i < a.size(); i += 4) {
    for (std::size_t c = 0; c < 3; ++c) {
      sum += static_cast<std::uint64_t>(std::abs(int{a[i + c]} - int{b[i + c]}));
      ++n;
    }
  }
  return static_cast<double>(sum) / static_cast<double>(n);
}

double mean_brightness(const Frame& a) {
  std::uint64_t sum = 0;
  for (std::size_t i = 0; i < a.size(); i += 4) sum += a[i] + a[i + 1] + a[i + 2];
  return static_cast<double>(sum) / (static_cast<double>(a.size() / 4) * 3.0);
}

// ---- golden hashes: 36 frames, 320x180, 60 fps, speed 960, seed 1 ----

struct Golden {
  Scene scene;
  const char* sha;
};
constexpr Golden kGolden[] = {
    {Scene::Motion, "92bcecab8c00591d062e4d1dd33e202dcc277015c395045b50d5955952443bae"},
    {Scene::Occlusion, "fb0835c97468402c92e68561dff3ebe3092041536b0f412a83872e0ff098b542"},
    {Scene::Hud, "94f80c7b22daddbe8ea3b1882ecb8b8f4924646371320b64ef8f82e2f1758a0e"},
    {Scene::Cut, "10c480b36abccedc7f5ba523d1849d43ef595e76e2f290c2217f101a7208a7ae"},
    {Scene::Transparency, "757e98f9d40b614d9161f54851670b7245b4836914567d841a226adccef99dbe"},
};

void test_golden_and_threads() {
  for (const Golden& g : kGolden) {
    const Config cfg = make_config(g.scene);
    const std::string one = hash_clip(cfg, 1);
    const std::string again = hash_clip(cfg, 1);
    const std::string two = hash_clip(cfg, 2);
    const std::string four = hash_clip(cfg, 4);
    if (one != g.sha) {
      std::fprintf(stderr, "golden %s: got %s\n", tw::synth::scene_name(g.scene), one.c_str());
    }
    TW_CHECK(one == g.sha);
    TW_CHECK(again == one);
    TW_CHECK(two == one);
    TW_CHECK(four == one);
  }
  // A different seed or speed must change the pixels (the hash is not constant).
  Config seeded = make_config(Scene::Motion, 320, 180, 60, 3);
  const std::string base = hash_clip(seeded, 1);
  seeded.seed = 2;
  TW_CHECK(hash_clip(seeded, 1) != base);
  Config slow = make_config(Scene::Motion, 320, 180, 60, 3, 100);
  TW_CHECK(hash_clip(slow, 1) != base);
}

void test_cross_fps() {
  const std::int64_t ks[] = {0, 1, 3, 7, 15, 16, 17, 31, 32, 45, 47, 50};
  for (Scene scene : kScenes) {
    for (const std::int64_t k : ks) {
      const Frame f60 = render(Generator(make_config(scene, 128, 72, 60, 1000)), k);
      const Frame f120 = render(Generator(make_config(scene, 128, 72, 120, 1000)), 2 * k);
      const Frame f240 = render(Generator(make_config(scene, 128, 72, 240, 1000)), 4 * k);
      const Frame f30 = render(Generator(make_config(scene, 128, 72, 30, 1000)), k / 2);
      TW_CHECK(f60 == f120);
      TW_CHECK(f60 == f240);
      if (k % 2 == 0) TW_CHECK(f60 == f30);
    }
  }
}

void test_displacement_math() {
  using tw::synth::displacement;
  using tw::synth::floor_div;
  using tw::synth::floor_mod;
  TW_CHECK(displacement(960, 1, 1, 1, 60) == 16 * 65536);
  TW_CHECK(displacement(1000, 1, 1, 1, 60) == 1000LL * 65536 / 60);  // 1092266, floored
  TW_CHECK(displacement(960, -3, 2, 1, 60) == -24 * 65536);
  TW_CHECK(displacement(1, -1, 3, 1, 1) == -21846);  // floor of -21845.33
  TW_CHECK(floor_div(-7, 2) == -4 && floor_div(7, -2) == -4 && floor_div(-8, 2) == -4);
  TW_CHECK(floor_div(7, 2) == 3 && floor_div(0, 5) == 0 && floor_div(-1, 65536) == -1);
  TW_CHECK(floor_mod(-1, 5) == 4 && floor_mod(-5, 5) == 0 && floor_mod(6, 5) == 1);
  // Rational time: the displacement of frame k at fps and 2k at 2 fps agree for many values.
  for (std::int64_t speed : {1, 7, 960, 2880}) {
    for (std::int64_t k = 0; k < 500; k += 7) {
      TW_CHECK(displacement(speed, 3, 2, k, 60) == displacement(speed, 3, 2, 2 * k, 120));
      TW_CHECK(displacement(speed, -1, 4, k, 24) == displacement(speed, -1, 4, 5 * k, 120));
    }
  }
}

void test_motion_moves_exactly() {
  // 960 px/s at 60 fps is 16 px per frame: frame k+1 is frame k shifted right by 16 px.
  const Generator gen(make_config(Scene::Motion, 320, 180, 60, 10, 960));
  const Frame a = render(gen, 3);
  const Frame b = render(gen, 4);
  bool shifted = true;
  for (int y = 0; y < 180 && shifted; ++y) {
    for (int x = 16; x < 320; ++x) {
      const std::size_t src = (static_cast<std::size_t>(y) * 320 + static_cast<std::size_t>(x - 16)) * 4;
      const std::size_t dst = (static_cast<std::size_t>(y) * 320 + static_cast<std::size_t>(x)) * 4;
      if (!std::equal(a.begin() + static_cast<std::ptrdiff_t>(src), a.begin() + static_cast<std::ptrdiff_t>(src) + 4,
                      b.begin() + static_cast<std::ptrdiff_t>(dst))) {
        shifted = false;
        break;
      }
    }
  }
  TW_CHECK(shifted);
  TW_CHECK(a != b);
  // The same at 240 fps: 4 px per frame, so frame 4 equals frame 0 shifted by 16 px.
  const Generator fast(make_config(Scene::Motion, 320, 180, 240, 10, 960));
  const Frame f0 = render(fast, 0);
  const Frame f4 = render(fast, 4);
  TW_CHECK(std::equal(f0.begin(), f0.begin() + (320 - 16) * 4, f4.begin() + 16 * 4));
  // Ground truth in the info matches speed * dt, and a non-integer displacement is floored.
  TW_CHECK(gen.info(4).layers[0].x == 4 * 16 * 65536);
  const Generator frac(make_config(Scene::Motion, 320, 180, 60, 10, 1000));
  TW_CHECK(frac.info(1).layers[0].x == 1092266);
  TW_CHECK(frac.info(3).layers[0].x == 3LL * 1000 * 65536 / 60);
  // 2880 px/s at 4K-sized frames stays in range (positions are 64-bit).
  const Generator big(make_config(Scene::Motion, 3840, 2160, 120, 10, 2880));
  TW_CHECK(big.info(99999999).layers[0].x == 2880LL * 65536 * 99999999 / 120);
}

void test_hud_opaque_is_static() {
  const Config cfg = make_config(Scene::Hud, 320, 180, 60, 20, 960);
  const Generator gen(cfg);
  const tw::synth::IRect p = tw::synth::hud_opaque_panel(cfg);
  const Frame f0 = render(gen, 0);
  bool panel_has_two_colors = false;
  for (std::int64_t k : {1, 5, 11, 19}) {
    const Frame f = render(gen, k);
    bool same = true;
    for (int y = p.y; y < p.y + p.h; ++y) {
      for (int x = p.x; x < p.x + p.w; ++x) {
        const std::size_t i = (static_cast<std::size_t>(y) * 320 + static_cast<std::size_t>(x)) * 4;
        if (!std::equal(f0.begin() + static_cast<std::ptrdiff_t>(i), f0.begin() + static_cast<std::ptrdiff_t>(i) + 4,
                        f.begin() + static_cast<std::ptrdiff_t>(i))) {
          same = false;
        }
        if (f[i] != f0[(static_cast<std::size_t>(p.y) * 320 + static_cast<std::size_t>(p.x)) * 4]) panel_has_two_colors = true;
      }
    }
    TW_CHECK(same);
    // The moving background clearly changes: the area under the semi-transparent panel and the
    // free area in the middle differ between frames.
    const std::size_t mid = (90 * 320 + 100) * 4;
    TW_CHECK(!std::equal(f0.begin() + static_cast<std::ptrdiff_t>(mid), f0.begin() + static_cast<std::ptrdiff_t>(mid) + 4,
                         f.begin() + static_cast<std::ptrdiff_t>(mid)));
    TW_CHECK(mean_abs_diff(f0, f) > 5.0);
  }
  TW_CHECK(panel_has_two_colors);
  // The semi-transparent panel is not opaque: its pixels change with the background.
  const tw::synth::IRect g = tw::synth::hud_glass_panel(cfg);
  const Frame f7 = render(gen, 7);
  int changed = 0;
  for (int y = g.y; y < g.y + g.h; ++y) {
    for (int x = g.x; x < g.x + g.w; ++x) {
      const std::size_t i = (static_cast<std::size_t>(y) * 320 + static_cast<std::size_t>(x)) * 4;
      if (f0[i] != f7[i] || f0[i + 1] != f7[i + 1] || f0[i + 2] != f7[i + 2]) ++changed;
    }
  }
  TW_CHECK(changed > g.w * g.h / 4);
  // The text band scrolls: its glyph pixels (a different color from the bar) move.
  const tw::synth::IRect band = tw::synth::hud_band(cfg);
  const Frame f1 = render(gen, 1);
  bool band_changes = false;
  for (int x = 0; x < 320; ++x) {
    const std::size_t i = (static_cast<std::size_t>(band.y + 4) * 320 + static_cast<std::size_t>(x)) * 4;
    if (f0[i] != f1[i]) band_changes = true;
  }
  TW_CHECK(band_changes);
}

void test_cut_scene() {
  const Config cfg = make_config(Scene::Cut, 320, 180, 60, 64, 120);
  const Generator gen(cfg);
  int cuts = 0;
  std::int64_t cut_frame = -1;
  for (std::int64_t k = 0; k < 64; ++k) {
    const tw::synth::FrameInfo fi = gen.info(k);
    if (fi.cut) {
      ++cuts;
      cut_frame = k;
    }
    // The scene index follows the rational time exactly.
    const bool after = fi.time_num * tw::synth::kCutDen >= tw::synth::kCutNum * fi.time_den;
    TW_CHECK(fi.scene_index == (after ? 1 : 0));
  }
  TW_CHECK(cuts == 1);
  TW_CHECK(cut_frame == 16);  // 15/60 s = 0.25 s is before 241/960 s, 16/60 s after
  TW_CHECK(!gen.info(15).cut && gen.info(16).cut && !gen.info(17).cut);
  TW_CHECK(gen.info(15).scene_index == 0 && gen.info(16).scene_index == 1);
  // The cut is at the same moment at every frame rate.
  for (int fps : {30, 120, 240}) {
    const Generator g(make_config(Scene::Cut, 320, 180, fps, 300, 120));
    std::int64_t first = -1;
    for (std::int64_t k = 0; k < 300; ++k) {
      if (g.info(k).cut) first = k;
    }
    TW_CHECK(first == (fps == 30 ? 8 : fps == 120 ? 31 : 61));
    const tw::synth::FrameInfo before = g.info(first - 1);
    const tw::synth::FrameInfo at = g.info(first);
    TW_CHECK(before.time_num * 960 < 241 * before.time_den);
    TW_CHECK(at.time_num * 960 >= 241 * at.time_den);
  }
  const Frame f14 = render(gen, 14);
  const Frame f15 = render(gen, 15);
  const Frame f16 = render(gen, 16);
  const Frame f17 = render(gen, 17);
  const double within = mean_abs_diff(f14, f15);
  const double across = mean_abs_diff(f15, f16);
  std::printf("cut: mean diff before %.2f, across %.2f, after %.2f\n", within, across,
              mean_abs_diff(f16, f17));
  TW_CHECK(across > 25.0);
  TW_CHECK(across > 3.0 * within);
  TW_CHECK(across > 3.0 * mean_abs_diff(f16, f17));
  // Flash: at t = 0.5 s (k = 60 at 120 fps) every pixel is white; fade: at t = 7/8 s every pixel
  // is black. Both are exact, and they come back to the normal picture later.
  const Generator g120(make_config(Scene::Cut, 320, 180, 120, 200, 120));
  const Frame flash = render(g120, 60);
  const Frame fade = render(g120, 105);
  TW_CHECK(std::all_of(flash.begin(), flash.end(), [](std::uint8_t v) { return v == 255; }));
  bool black = true;
  for (std::size_t i = 0; i < fade.size(); i += 4) {
    black = black && fade[i] == 0 && fade[i + 1] == 0 && fade[i + 2] == 0 && fade[i + 3] == 255;
  }
  TW_CHECK(black);
  TW_CHECK(mean_brightness(render(g120, 66)) > mean_brightness(render(g120, 40)) + 20);  // flash tail
  TW_CHECK(mean_brightness(render(g120, 40)) > 60 && mean_brightness(render(g120, 130)) > 60);
}

void test_occlusion_crossing() {
  const Config cfg = make_config(Scene::Occlusion, 320, 180, 60, 60, 120);
  const Generator gen(cfg);
  const std::int64_t extent = 320LL * 65536;
  bool a_before_b = false, overlapped = false, a_after_b = false;
  for (std::int64_t k = 0; k < 59; ++k) {
    const auto r0 = gen.object_rects(k);
    const auto r1 = gen.object_rects(k + 1);
    TW_CHECK(r0.size() == 3);
    const auto& a = r0[1];  // 2x speed to the right
    const auto& b = r0[2];  // 1.5x speed to the left
    const std::int64_t da = r1[1].left - a.left;
    const std::int64_t db = r1[2].left - b.left;
    const std::int64_t wa = a.right - a.left;
    const std::int64_t wb = b.right - b.left;
    // Each step is the nominal motion (240 and -180 px/s at 60 fps, floored) or a wrap.
    TW_CHECK(da == 4 * 65536 || da == 4 * 65536 - 1 || da == 4 * 65536 + 1 || da == 4 * 65536 - (extent + wa));
    TW_CHECK(db == -3 * 65536 || db == -3 * 65536 - 1 || db == -3 * 65536 + 1 || db == -3 * 65536 + (extent + wb));
    const bool overlap_x = a.left < b.right && b.left < a.right;
    const std::int64_t ca = a.left + wa / 2, cb = b.left + wb / 2;
    if (!overlapped && !overlap_x && ca < cb) a_before_b = true;
    if (overlap_x) overlapped = true;
    if (overlapped && !overlap_x && ca > cb) a_after_b = true;
  }
  TW_CHECK(a_before_b && overlapped && a_after_b);
  // The info reports the same corners.
  const auto r = gen.object_rects(10);
  TW_CHECK(gen.info(10).layers[1].x == r[0].left && gen.info(10).layers[2].x == r[1].left);
  // Objects are opaque: the middle of the front object does not show the background.
  const Frame f = render(gen, 10);
  TW_CHECK(f != render(Generator(make_config(Scene::Motion, 320, 180, 60, 60, 120)), 10));
}

void test_alpha_blend() {
  using tw::synth::blend_channel;
  bool exact_ends = true;
  bool rounds = true;
  for (int d = 0; d < 256; ++d) {
    for (int s = 0; s < 256; ++s) {
      exact_ends = exact_ends && blend_channel(static_cast<std::uint8_t>(d), static_cast<std::uint8_t>(s), 0) == d &&
                   blend_channel(static_cast<std::uint8_t>(d), static_cast<std::uint8_t>(s), 255) == s;
      for (int a = 0; a < 256; ++a) {
        const int x = d * (255 - a) + s * a;
        const int want = (2 * x + 255) / 510;  // round half up of x / 255
        rounds = rounds && blend_channel(static_cast<std::uint8_t>(d), static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(a)) == want;
      }
    }
  }
  TW_CHECK(exact_ends);
  TW_CHECK(rounds);
}

void test_no_seam() {
  const Generator gen(make_config(Scene::Motion, 320, 180, 60, 10, 960));
  const std::int64_t period = 16384LL * 65536;  // the largest octave repeats every 16384 px
  std::uint8_t a[3], b[3];
  bool periodic = true;
  for (std::int64_t u : {-70000000LL, -65537LL, -1LL, 0LL, 1LL, 12345678LL}) {
    for (std::int64_t v : {-3000000LL, -1LL, 0LL, 99999LL}) {
      gen.sample_background(u, v, a);
      gen.sample_background(u + period, v, b);
      periodic = periodic && std::equal(a, a + 3, b);
      gen.sample_background(u, v + period, b);
      periodic = periodic && std::equal(a, a + 3, b);
      gen.sample_background(u - 3 * period, v, b);
      periodic = periodic && std::equal(a, a + 3, b);
    }
  }
  TW_CHECK(periodic);
  // Walking in 1/16 px steps across 0, across the lattice wrap at 256 cells of the finest octave
  // (512 px) and across the period never jumps: a seam would be a jump of tens of levels.
  int max_step = 0;
  for (std::int64_t centre : {0LL, 512LL * 65536, -512LL * 65536, period, -period, 4096LL * 65536}) {
    for (std::int64_t u = centre - 3 * 65536; u < centre + 3 * 65536; u += 4096) {
      gen.sample_background(u, 7 * 65536 + 123, a);
      gen.sample_background(u + 4096, 7 * 65536 + 123, b);
      for (int c = 0; c < 3; ++c) max_step = std::max(max_step, std::abs(a[c] - b[c]));
    }
  }
  std::printf("no seam: largest step over 1/16 px is %d\n", max_step);
  TW_CHECK(max_step <= 4);
  // Whole frames at a small time (sampling coordinates cross zero) and at a huge time: the largest
  // difference between neighbouring pixels stays at the texture's own slope.
  for (std::int64_t k : {1, 100000, 99999999}) {
    const Frame f = render(gen, k);
    int step = 0;
    for (int y = 0; y < 180; ++y) {
      for (int x = 0; x + 1 < 320; ++x) {
        const std::size_t i = (static_cast<std::size_t>(y) * 320 + static_cast<std::size_t>(x)) * 4;
        for (int c = 0; c < 3; ++c) step = std::max(step, std::abs(f[i + static_cast<std::size_t>(c)] - f[i + 4 + static_cast<std::size_t>(c)]));
      }
    }
    TW_CHECK(step <= 48);
  }
  // Moving objects wrap from one side to the other without ever being drawn half way: the left
  // edge always lies in [-width, frame width).
  const Generator occ(make_config(Scene::Occlusion, 320, 180, 60, 600, 960));
  for (std::int64_t k = 0; k < 600; ++k) {
    for (const auto& r : occ.object_rects(k)) {
      TW_CHECK(r.left >= -(r.right - r.left) && r.left < 320LL * 65536);
      TW_CHECK(r.top >= -(r.bottom - r.top) && r.top < 180LL * 65536);
    }
  }
}

void test_transparency() {
  const Generator gen(make_config(Scene::Transparency, 320, 180, 60, 20, 960));
  const Frame f0 = render(gen, 0);
  const Frame f1 = render(gen, 1);
  TW_CHECK(f0 != f1);
  TW_CHECK(gen.info(0).layers.size() == 5);
  // Compared with the plain background the layers add something (alpha is not 0 or 255 here).
  const Frame bg = render(Generator(make_config(Scene::Motion, 320, 180, 60, 20, 960)), 0);
  const double d = mean_abs_diff(f0, bg);
  TW_CHECK(d > 3.0 && d < 60.0);
}

void test_invalid_arguments() {
  using tw::synth::Options;
  using tw::synth::parse_args;
  const std::vector<std::string> good = {"--scene", "motion", "--width", "320", "--height", "180",
                                         "--fps", "60", "--frames", "5", "--out", "x.raw"};
  const auto refused = [&](std::vector<std::string> extra) {
    std::vector<std::string> args = good;
    args.insert(args.end(), extra.begin(), extra.end());
    Options o;
    std::string err;
    const bool ok = parse_args(args, o, err);
    TW_CHECK(ok || !err.empty());
    return !ok;
  };
  Options o;
  std::string err;
  TW_CHECK(parse_args(good, o, err) && err.empty());
  TW_CHECK(o.cfg.width == 320 && o.cfg.frames == 5 && o.cfg.speed == 960 && o.out == "x.raw");
  TW_CHECK(parse_args({"--help"}, o, err) && o.help);
  TW_CHECK(refused({"--bogus", "1"}));
  TW_CHECK(refused({"--width", "100"}));  // repeated
  TW_CHECK(refused({"--speed"}));         // missing value
  TW_CHECK(refused({"--speed", "-5"}));
  TW_CHECK(refused({"--speed", "20001"}));
  TW_CHECK(refused({"--speed", "12x"}));
  TW_CHECK(refused({"--speed", ""}));
  TW_CHECK(refused({"--speed", "+5"}));
  TW_CHECK(refused({"--speed", "99999999999999999999"}));
  TW_CHECK(refused({"--seed", "4294967296"}));
  TW_CHECK(refused({"--threads", "0"}));
  TW_CHECK(refused({"--threads", "5"}));
  TW_CHECK(refused({"--info", ""}));
  const auto with = [&](const std::string& key, const std::string& value) {
    std::vector<std::string> args;
    for (std::size_t i = 0; i < good.size(); i += 2) {
      if (good[i] == key) {
        args.push_back(key);
        args.push_back(value);
      } else {
        args.push_back(good[i]);
        args.push_back(good[i + 1]);
      }
    }
    Options oo;
    std::string e;
    const bool ok = parse_args(args, oo, e);
    return !ok && !e.empty();
  };
  TW_CHECK(with("--width", "63") && with("--width", "8193") && with("--width", "0") && with("--width", "-320"));
  TW_CHECK(with("--height", "63") && with("--height", "8193"));
  TW_CHECK(with("--fps", "0") && with("--fps", "1001") && with("--fps", "-60"));
  TW_CHECK(with("--frames", "0") && with("--frames", "100000001") && with("--frames", "-1"));
  TW_CHECK(with("--scene", "bogus") && with("--scene", "") && with("--scene", "Motion"));
  TW_CHECK(with("--out", ""));
  TW_CHECK(!with("--width", "64") && !with("--width", "8192") && !with("--fps", "1000"));
  // Each required option is needed.
  for (std::size_t drop = 0; drop < good.size(); drop += 2) {
    std::vector<std::string> args;
    for (std::size_t i = 0; i < good.size(); ++i) {
      if (i != drop && i != drop + 1) args.push_back(good[i]);
    }
    Options oo;
    std::string e;
    TW_CHECK(!parse_args(args, oo, e) && !e.empty());
  }
  TW_CHECK(!tw::synth::parse_scene("nope").has_value() && tw::synth::parse_scene("hud") == Scene::Hud);
  TW_CHECK(tw::synth::usage().find("odd") != std::string::npos);
}

// ---- running the real program ----

struct Spawned {
  tw::Handle process;
  tw::Handle read_end;
};

bool spawn_with_stdout_pipe(const std::wstring& exe, const std::vector<std::wstring>& args, Spawned& out) {
  SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  HANDLE r = nullptr, w = nullptr;
  if (!CreatePipe(&r, &w, &inherit, 1 << 16)) return false;
  tw::Handle read_end(r), write_end(w);
  SetHandleInformation(read_end.get(), HANDLE_FLAG_INHERIT, 0);
  tw::Handle nul(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!nul) return false;
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = nul.get();
  si.hStdOutput = write_end.get();
  si.hStdError = nul.get();
  PROCESS_INFORMATION pi{};
  std::wstring cmd = tw::build_command_line(exe, args);
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    return false;
  }
  CloseHandle(pi.hThread);
  out.process.reset(pi.hProcess);
  out.read_end = std::move(read_end);
  return true;  // write_end and nul close here: only the child holds the write end now
}

void test_program(const std::wstring& exe) {
  // Binary stdout: the bytes read from the pipe are exactly the frames (no CRLF translation).
  Config cfg = make_config(Scene::Occlusion, 320, 180, 60, 3, 960);
  Spawned s;
  TW_CHECK(spawn_with_stdout_pipe(exe,
                                  {L"--scene", L"occlusion", L"--width", L"320", L"--height", L"180", L"--fps", L"60",
                                   L"--frames", L"3", L"--speed", L"960", L"--out", L"-"},
                                  s));
  std::vector<std::uint8_t> bytes;
  std::vector<std::uint8_t> chunk(1 << 16);
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(s.read_end.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &got, nullptr) || got == 0) break;
    bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + got);
  }
  TW_CHECK(WaitForSingleObject(s.process.get(), 30000) == WAIT_OBJECT_0);
  DWORD code = 99;
  GetExitCodeProcess(s.process.get(), &code);
  TW_CHECK(code == 0);
  const Generator gen(cfg);
  TW_CHECK(bytes.size() == 3 * gen.frame_bytes());
  tw::synth::Sha256 sha;
  sha.update(bytes.data(), bytes.size());
  TW_CHECK(sha.finish_hex() == hash_clip(cfg, 1));

  // A closed pipe is an error exit, not a hang and not a success.
  Spawned broken;
  TW_CHECK(spawn_with_stdout_pipe(exe,
                                  {L"--scene", L"hud", L"--width", L"320", L"--height", L"180", L"--fps", L"60",
                                   L"--frames", L"100000", L"--out", L"-"},
                                  broken));
  broken.read_end.reset();
  const DWORD waited = WaitForSingleObject(broken.process.get(), 30000);
  TW_CHECK(waited == WAIT_OBJECT_0);
  if (waited != WAIT_OBJECT_0) TerminateProcess(broken.process.get(), 99);
  DWORD code2 = 0;
  GetExitCodeProcess(broken.process.get(), &code2);
  TW_CHECK(code2 == 1);

  // File output and the info file.
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "tw-synth-test";
  fs::create_directories(dir);
  tw::synth::Options o;
  o.cfg = make_config(Scene::Cut, 128, 72, 60, 20, 960);
  o.out = (dir / "clip.raw").string();
  o.info = (dir / "clip.json").string();
  std::string err, sha_hex;
  TW_CHECK(tw::synth::run(o, err, &sha_hex) == 0);
  TW_CHECK(sha_hex == hash_clip(o.cfg, 1));
  TW_CHECK(fs::file_size(dir / "clip.raw") == 20u * 128 * 72 * 4);
  std::ifstream in(dir / "clip.json", std::ios::binary);
  const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  TW_CHECK(json.find("\"sha256\":\"" + sha_hex + "\"") != std::string::npos);
  TW_CHECK(json.find("\"k\":1,\"time\":{\"num\":1,\"den\":60},\"scene_index\":0,\"cut\":false,\"layers\":[[1048576,0],") != std::string::npos);
  TW_CHECK(json.find("\"k\":16,\"time\":{\"num\":4,\"den\":15},\"scene_index\":1,\"cut\":true") != std::string::npos);
  TW_CHECK(json.find("\"k\":0,\"time\":{\"num\":0,\"den\":1}") != std::string::npos);
  std::size_t cut_flags = 0;
  for (std::size_t pos = json.find("\"cut\":true"); pos != std::string::npos; pos = json.find("\"cut\":true", pos + 1)) ++cut_flags;
  TW_CHECK(cut_flags == 1);
  // The program refuses a bad command line with exit code 2.
  Spawned bad;
  TW_CHECK(spawn_with_stdout_pipe(exe, {L"--scene", L"motion"}, bad));
  TW_CHECK(WaitForSingleObject(bad.process.get(), 30000) == WAIT_OBJECT_0);
  DWORD code3 = 0;
  GetExitCodeProcess(bad.process.get(), &code3);
  TW_CHECK(code3 == 2);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: synth_test <path to tw-synth.exe>\n");
    return 2;
  }
  const auto exe = tw::utf8_to_wide(argv[1]);
  if (!exe) return 2;
  const auto start = std::chrono::steady_clock::now();
  test_alpha_blend();
  test_displacement_math();
  test_invalid_arguments();
  test_motion_moves_exactly();
  test_no_seam();
  test_cross_fps();
  test_hud_opaque_is_static();
  test_cut_scene();
  test_occlusion_crossing();
  test_transparency();
  test_program(*exe);
  test_golden_and_threads();
  std::printf("synth_test took %.1f s\n",
              std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
  return TW_CHECK_RESULT();
}
