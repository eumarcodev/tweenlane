#include "synth.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <numeric>

#include <windows.h>

namespace tw::synth {

namespace {

constexpr std::int64_t kOne = 65536;  // 1 px in 16.16

std::uint64_t hash64(std::uint64_t x) {
  x += 0x9E3779B97F4A7C15ULL;
  x ^= x >> 30;
  x *= 0xBF58476D1CE4E5B9ULL;
  x ^= x >> 27;
  x *= 0x94D049BB133111EBULL;
  x ^= x >> 31;
  return x;
}

int div255_round(int x) {  // exact round(x / 255) for 0 <= x <= 65025
  x += 128;
  return (x + (x >> 8)) >> 8;
}

std::int64_t overlap(std::int64_t a0, std::int64_t a1, std::int64_t b0, std::int64_t b1) {
  return std::max<std::int64_t>(0, std::min(a1, b1) - std::max(a0, b0));
}

// Left (or top) edge of a sprite that started at `start` px and moved by `disp` (16.16), wrapped
// so that it re-enters from outside the frame: the result is in [-size, extent).
std::int64_t wrap_pos(std::int64_t start16, std::int64_t disp16, std::int64_t extent16,
                      std::int64_t size16) {
  return floor_mod(start16 + size16 + disp16, extent16 + size16) - size16;
}

// Blend a color into one RGBA pixel.
void put(std::uint8_t* px, const std::uint8_t* rgb, int alpha) {
  if (alpha <= 0) return;
  if (alpha >= 255) {
    px[0] = rgb[0];
    px[1] = rgb[1];
    px[2] = rgb[2];
    return;
  }
  const auto a = static_cast<std::uint8_t>(alpha);
  px[0] = blend_channel(px[0], rgb[0], a);
  px[1] = blend_channel(px[1], rgb[1], a);
  px[2] = blend_channel(px[2], rgb[2], a);
}

// Text-like glyph: 5x7 bits from a hash, about one cell in five is a space.
bool glyph_on(std::uint32_t seed, std::int64_t index, int gx, int gy) {
  const std::uint64_t h =
      hash64(static_cast<std::uint64_t>(index) * 0x9E3779B97F4A7C15ULL + seed + 0x51ED);
  if (h % 5 == 0) return false;
  return ((h >> 8) >> (gy * 5 + gx)) & 1;
}

// Is pixel (x, y) on a glyph of the text block that fills rect r? Cells are 6u x 9u, glyphs 5u x 7u.
bool text_pixel(const IRect& r, int u, int x, int y, std::uint32_t seed, int salt) {
  const int lx = x - r.x - 2 * u;
  const int ly = y - r.y - 2 * u;
  if (lx < 0 || ly < 0) return false;
  const int cols = (r.w - 4 * u) / (6 * u);
  const int rows = (r.h - 4 * u) / (9 * u);
  const int cx = lx / (6 * u);
  const int cy = ly / (9 * u);
  if (cx >= cols || cy >= rows) return false;
  const int gx = (lx % (6 * u)) / u;
  const int gy = (ly % (9 * u)) / u;
  if (gx > 4 || gy > 6) return false;
  return glyph_on(seed, static_cast<std::int64_t>(cy) * 97 + cx + salt, gx, gy);
}

int unit_for(const Config& cfg) { return std::max(1, cfg.height / 180); }

}  // namespace

// ---- arithmetic ----

std::int64_t floor_div(std::int64_t a, std::int64_t b) {
  std::int64_t q = a / b;
  if (a % b != 0 && ((a < 0) != (b < 0))) --q;
  return q;
}

std::int64_t floor_mod(std::int64_t a, std::int64_t b) { return a - floor_div(a, b) * b; }

std::int64_t displacement(std::int64_t speed, std::int64_t num, std::int64_t den, std::int64_t k,
                          int fps) {
  return floor_div(speed * num * kOne * k, den * fps);
}

std::uint8_t blend_channel(std::uint8_t dst, std::uint8_t src, std::uint8_t alpha) {
  return static_cast<std::uint8_t>(div255_round(dst * (255 - alpha) + src * alpha));
}

// ---- scenes ----

const char* scene_name(Scene scene) {
  switch (scene) {
    case Scene::Motion: return "motion";
    case Scene::Occlusion: return "occlusion";
    case Scene::Hud: return "hud";
    case Scene::Cut: return "cut";
    case Scene::Transparency: return "transparency";
  }
  return "?";
}

std::optional<Scene> parse_scene(std::string_view name) {
  for (Scene s : {Scene::Motion, Scene::Occlusion, Scene::Hud, Scene::Cut, Scene::Transparency}) {
    if (name == scene_name(s)) return s;
  }
  return std::nullopt;
}

std::vector<std::string_view> layer_names(Scene scene) {
  switch (scene) {
    case Scene::Motion: return {"background"};
    case Scene::Occlusion: return {"background", "object_0", "object_1", "object_2"};
    case Scene::Hud: return {"background", "text_band"};
    case Scene::Cut: return {"background", "object"};
    case Scene::Transparency: return {"background", "haze_0", "haze_1", "particles", "rain"};
  }
  return {};
}

std::string validate(const Config& cfg) {
  if (cfg.width < kMinSize || cfg.width > kMaxSize) return "width must be 64 to 8192";
  if (cfg.height < kMinSize || cfg.height > kMaxSize) return "height must be 64 to 8192";
  if (cfg.fps < 1 || cfg.fps > kMaxFps) return "fps must be 1 to 1000";
  if (cfg.frames < 1 || cfg.frames > kMaxFrames) return "frames must be 1 to 100000000";
  if (cfg.speed < 0 || cfg.speed > kMaxSpeed) return "speed must be 0 to 20000 px/s";
  return {};
}

IRect hud_opaque_panel(const Config& cfg) {
  const int u = unit_for(cfg);
  return {8 * u, 8 * u, cfg.width / 3, 31 * u};
}

IRect hud_glass_panel(const Config& cfg) {
  const int u = unit_for(cfg);
  const int w = cfg.width / 4;
  return {cfg.width - 8 * u - w, 8 * u, w, 31 * u};
}

IRect hud_band(const Config& cfg) {
  const int u = unit_for(cfg);
  return {0, cfg.height - 13 * u, cfg.width, 13 * u};
}

// ---- textures ----

// Value noise on a 256 x 256 lattice with a power-of-two cell size per octave, bilinearly
// sampled at 16.16 coordinates. The lattice wraps, so the pattern repeats without a seam.
class Texture {
 public:
  struct Spec {
    int shift;   // cell size is 2^shift px
    int weight;  // the weights of one texture add up to 256
  };

  // tint 0: independent random color per cell. Otherwise one random gray per cell, multiplied by
  // the tint color, so the texture is monochrome and easy to tell from the rainbow background.
  Texture(std::uint32_t seed, std::initializer_list<Spec> specs, std::uint32_t tint = 0) {
    int octave = 0;
    for (const Spec& spec : specs) {
      Octave o;
      o.shift = spec.shift;
      o.weight = spec.weight;
      o.cells.resize(256 * 256);
      for (std::uint32_t i = 0; i < 256 * 256; ++i) {
        const std::uint64_t key = (static_cast<std::uint64_t>(seed) << 40) ^
                                  (static_cast<std::uint64_t>(octave) << 32) ^ i;
        std::uint32_t cell = static_cast<std::uint32_t>(hash64(key)) & 0xFFFFFF;
        if (tint != 0) {
          const std::uint32_t gray = cell & 255;
          cell = (((gray * ((tint >> 16) & 255)) / 255) << 16) |
                 (((gray * ((tint >> 8) & 255)) / 255) << 8) | ((gray * (tint & 255)) / 255);
        }
        o.cells[i] = cell;
      }
      octaves_.push_back(std::move(o));
      ++octave;
    }
  }

  void sample(std::int64_t u, std::int64_t v, std::uint8_t* rgb) const {
    std::int64_t acc[3] = {0, 0, 0};
    for (const Octave& o : octaves_) {
      const std::int64_t cu = u >> o.shift;  // arithmetic shift: floor for negatives
      const std::int64_t cv = v >> o.shift;
      const int ix0 = static_cast<int>((cu >> 16) & 255);
      const int iy0 = static_cast<int>((cv >> 16) & 255);
      const int ix1 = (ix0 + 1) & 255;
      const int iy1 = (iy0 + 1) & 255;
      const std::int64_t fx = (cu & 0xFFFF) >> 4;  // 12-bit fractions
      const std::int64_t fy = (cv & 0xFFFF) >> 4;
      const std::uint32_t c00 = o.cells[static_cast<std::size_t>(iy0 * 256 + ix0)];
      const std::uint32_t c10 = o.cells[static_cast<std::size_t>(iy0 * 256 + ix1)];
      const std::uint32_t c01 = o.cells[static_cast<std::size_t>(iy1 * 256 + ix0)];
      const std::uint32_t c11 = o.cells[static_cast<std::size_t>(iy1 * 256 + ix1)];
      for (int ch = 0; ch < 3; ++ch) {
        const int sh = ch * 8;
        const std::int64_t a = (c00 >> sh) & 255, b = (c10 >> sh) & 255;
        const std::int64_t c = (c01 >> sh) & 255, d = (c11 >> sh) & 255;
        const std::int64_t top = a * (4096 - fx) + b * fx;
        const std::int64_t bot = c * (4096 - fx) + d * fx;
        const std::int64_t val = (top * (4096 - fy) + bot * fy) >> 24;
        acc[ch] += val * o.weight;
      }
    }
    for (int ch = 0; ch < 3; ++ch) rgb[ch] = static_cast<std::uint8_t>(acc[ch] >> 8);
  }

 private:
  struct Octave {
    int shift = 0;
    int weight = 0;
    std::vector<std::uint32_t> cells;
  };
  std::vector<Octave> octaves_;
};

// ---- generator ----

struct Generator::Sprite {
  std::int64_t left = 0, top = 0, right = 0, bottom = 0;  // 16.16
  int tex = -1;                                           // -1: solid color
  std::uint8_t color[3] = {0, 0, 0};
  int alpha = 255;
};

struct Generator::Particle {
  int x0 = 0, y0 = 0;  // start position in px
  int w = 0, h = 0;
  int nx = 0, ny = 0, den = 1;  // velocity is speed * n / den
  std::uint8_t color[3] = {0, 0, 0};
};

struct Generator::Plan {
  int bg_tex = 0;
  Layer bg;
  std::vector<Sprite> sprites;
  bool hud = false;
  std::int64_t band_shift = 0;  // text band content moves left by this much
  int flash = 0;                // 0..255 toward white
  int fade = 0;                 // 0..255 toward black
  int scene_index = 0;
  bool cut = false;
  std::vector<Layer> layers;
};

Generator::~Generator() = default;

Generator::Generator(const Config& cfg) : cfg_(cfg), unit_(unit_for(cfg)) {
  const std::uint32_t s = cfg.seed * 16u;
  const auto bg = {Texture::Spec{6, 96}, Texture::Spec{4, 80}, Texture::Spec{2, 48},
                   Texture::Spec{1, 32}};
  const auto obj = {Texture::Spec{5, 128}, Texture::Spec{3, 80}, Texture::Spec{1, 48}};
  const auto haze = {Texture::Spec{6, 160}, Texture::Spec{3, 96}};
  tex_.emplace_back(s + 1, bg);
  tex_.emplace_back(s + 2, bg);
  tex_.emplace_back(s + 3, obj, 0xFFC060);
  tex_.emplace_back(s + 4, obj, 0x60FFA0);
  tex_.emplace_back(s + 5, obj, 0xFF60A0);
  tex_.emplace_back(s + 6, haze, 0xFFFFFF);
  tex_.emplace_back(s + 7, haze, 0x80C0FF);

  const int u = unit_;
  const int w = cfg.width, h = cfg.height;
  const int particle_count = 24 + w * h / 20000;
  for (int i = 0; i < particle_count; ++i) {
    const std::uint64_t r = hash64((static_cast<std::uint64_t>(cfg.seed) << 32) ^ 0x1000u ^ static_cast<std::uint64_t>(i));
    Particle p;
    p.w = p.h = u * (2 + static_cast<int>(r % 3));
    p.x0 = static_cast<int>((r >> 8) % static_cast<std::uint64_t>(w));
    p.y0 = static_cast<int>((r >> 24) % static_cast<std::uint64_t>(h));
    p.nx = (1 + static_cast<int>((r >> 40) % 6)) * (((r >> 46) & 1) ? -1 : 1);
    p.ny = static_cast<int>((r >> 47) % 5) - 2;
    p.den = 2;
    p.color[0] = static_cast<std::uint8_t>(170 + ((r >> 52) & 63));
    p.color[1] = static_cast<std::uint8_t>(170 + ((r >> 56) & 63));
    p.color[2] = static_cast<std::uint8_t>(130 + ((r >> 58) & 63));
    particles_.push_back(p);
  }
  const int rain_count = 16 + w / 12;
  for (int i = 0; i < rain_count; ++i) {
    const std::uint64_t r = hash64((static_cast<std::uint64_t>(cfg.seed) << 32) ^ 0x2000u ^ static_cast<std::uint64_t>(i));
    Particle p;
    p.w = u;
    p.h = 10 * u;
    p.x0 = static_cast<int>((r >> 8) % static_cast<std::uint64_t>(w));
    p.y0 = static_cast<int>((r >> 24) % static_cast<std::uint64_t>(h));
    p.nx = 1;
    p.ny = 2 + static_cast<int>((r >> 40) % 3);
    p.den = 4;
    p.color[0] = 170;
    p.color[1] = 200;
    p.color[2] = 255;
    rain_.push_back(p);
  }
}

Generator::Plan Generator::plan(std::int64_t k) const {
  Plan p;
  const std::int64_t W = cfg_.width, H = cfg_.height;
  const auto D = [&](std::int64_t num, std::int64_t den) {
    return displacement(cfg_.speed, num, den, k, cfg_.fps);
  };
  const auto object = [&](int tex, std::int64_t w, std::int64_t h, std::int64_t x0,
                          std::int64_t y0, std::int64_t dx, std::int64_t dy) {
    Sprite s;
    s.left = wrap_pos(x0 * kOne, dx, W * kOne, w * kOne);
    s.top = wrap_pos(y0 * kOne, dy, H * kOne, h * kOne);
    s.right = s.left + w * kOne;
    s.bottom = s.top + h * kOne;
    s.tex = tex;
    return s;
  };
  const auto add = [&](const Sprite& s) {
    p.sprites.push_back(s);
    p.layers.push_back({s.left, s.top});
  };
  const auto haze = [&](int tex, std::int64_t w, std::int64_t h, std::int64_t x0, std::int64_t y0,
                        std::int64_t dx, int alpha) {
    Sprite s = object(tex, w, h, x0, y0, dx, 0);
    s.alpha = alpha;
    add(s);
  };
  const auto group = [&](const std::vector<Particle>& list, int alpha) {
    for (const Particle& q : list) {
      Sprite s;
      s.left = wrap_pos(q.x0 * kOne, displacement(cfg_.speed, q.nx, q.den, k, cfg_.fps),
                        W * kOne, q.w * kOne);
      s.top = wrap_pos(q.y0 * kOne, displacement(cfg_.speed, q.ny, q.den, k, cfg_.fps),
                       H * kOne, q.h * kOne);
      s.right = s.left + q.w * kOne;
      s.bottom = s.top + q.h * kOne;
      std::copy(q.color, q.color + 3, s.color);
      s.alpha = alpha;
      p.sprites.push_back(s);
    }
  };

  p.scene_index = (k * kCutDen >= kCutNum * cfg_.fps) ? 1 : 0;
  p.cut = cfg_.scene == Scene::Cut && p.scene_index == 1 && k >= 1 &&
          ((k - 1) * kCutDen < kCutNum * cfg_.fps);

  switch (cfg_.scene) {
    case Scene::Motion:
      p.scene_index = 0;
      p.bg = {D(1, 1), 0};
      p.layers.push_back(p.bg);
      break;
    case Scene::Occlusion:
      p.scene_index = 0;
      p.bg = {D(1, 1), 0};
      p.layers.push_back(p.bg);
      add(object(4, H / 6, H / 6, W / 2, H * 3 / 5, D(1, 2), D(1, 3)));
      add(object(2, W / 5, H / 4, W / 10, H / 5, D(2, 1), 0));
      add(object(3, W / 6, H / 3, W * 4 / 5, H * 7 / 20, D(-3, 2), 0));
      break;
    case Scene::Hud:
      p.scene_index = 0;
      p.bg = {D(1, 1), 0};
      p.layers.push_back(p.bg);
      p.hud = true;
      p.band_shift = D(1, 2);
      p.layers.push_back({-p.band_shift, 0});
      break;
    case Scene::Cut: {
      p.bg_tex = p.scene_index;
      p.bg = {p.scene_index == 0 ? D(1, 1) : D(-1, 1), 0};
      p.layers.push_back(p.bg);
      const Sprite o = object(2, W / 5, H / 3, W * 3 / 4, H / 3, D(-3, 2), 0);
      p.layers.push_back({o.left, o.top});
      if (p.scene_index == 1) p.sprites.push_back(o);
      // Flash (t in [1/2, 5/8) s) and a fade to black and back (t in [3/4, 1) s).
      const std::int64_t fps = cfg_.fps;
      if (2 * k >= fps && 8 * k < 5 * fps) p.flash = static_cast<int>(floor_div(255 * (5 * fps - 8 * k), fps));
      const std::int64_t d = std::abs(8 * k - 7 * fps);
      if (d < fps) p.fade = static_cast<int>(floor_div(255 * (fps - d), fps));
      p.flash = std::clamp(p.flash, 0, 255);
      p.fade = std::clamp(p.fade, 0, 255);
      break;
    }
    case Scene::Transparency:
      p.scene_index = 0;
      p.bg = {D(1, 1), 0};
      p.layers.push_back(p.bg);
      haze(5, W * 3 / 5, H / 2, W / 10, H / 10, D(-1, 2), 90);
      haze(6, W / 2, H * 2 / 5, W / 2, H / 2, D(3, 2), 110);
      p.layers.push_back({D(1, 1), 0});
      p.layers.push_back({D(1, 4), D(3, 1)});
      group(particles_, 150);
      group(rain_, 100);
      break;
  }
  return p;
}

FrameInfo Generator::info(std::int64_t k) const {
  const Plan p = plan(k);
  FrameInfo fi;
  fi.k = k;
  const std::int64_t g = std::gcd(k, static_cast<std::int64_t>(cfg_.fps));
  fi.time_num = k / g;
  fi.time_den = cfg_.fps / g;
  fi.scene_index = p.scene_index;
  fi.cut = p.cut;
  fi.layers = p.layers;
  return fi;
}

std::vector<Rect16> Generator::object_rects(std::int64_t k) const {
  std::vector<Rect16> out;
  for (const Sprite& s : plan(k).sprites) {
    if (s.tex >= 0 && s.alpha == 255) out.push_back({s.left, s.top, s.right, s.bottom});
  }
  return out;
}

void Generator::sample_background(std::int64_t u, std::int64_t v, std::uint8_t* rgb) const {
  tex_[0].sample(u, v, rgb);
}

namespace {

// Win32 threads instead of std::thread: <thread> includes the CRT's <process.h>, which the
// include path of tools/common shadows with its own process.h.
DWORD WINAPI run_job(LPVOID param) {
  (*static_cast<std::function<void()>*>(param))();
  return 0;
}

}  // namespace

void Generator::render(std::int64_t k, std::uint8_t* rgba, int threads) const {
  const Plan p = plan(k);
  threads = std::clamp(threads, 1, kMaxThreads);
  const int rows = (cfg_.height + threads - 1) / threads;
  std::vector<std::function<void()>> jobs;
  jobs.reserve(static_cast<std::size_t>(threads));
  std::vector<HANDLE> handles;
  for (int t = 1; t < threads; ++t) {
    const int y0 = t * rows;
    const int y1 = std::min(cfg_.height, y0 + rows);
    if (y0 >= y1) continue;
    jobs.emplace_back([this, &p, rgba, y0, y1] { render_rows(p, rgba, y0, y1); });
    HANDLE h = CreateThread(nullptr, 0, run_job, &jobs.back(), 0, nullptr);
    if (h != nullptr) {
      handles.push_back(h);
    } else {
      jobs.back()();  // could not start a thread: do the rows here
    }
  }
  render_rows(p, rgba, 0, std::min(cfg_.height, rows));
  for (HANDLE h : handles) {
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
  }
}

void Generator::render_rows(const Plan& p, std::uint8_t* rgba, int y0, int y1) const {
  const int W = cfg_.width;
  const int u = unit_;
  const Texture& bg = tex_[static_cast<std::size_t>(p.bg_tex)];
  const IRect panel = hud_opaque_panel(cfg_);
  const IRect glass = hud_glass_panel(cfg_);
  const IRect band = hud_band(cfg_);
  const std::uint8_t panel_bg[3] = {20, 24, 44}, panel_fg[3] = {235, 235, 140};
  const std::uint8_t glass_bg[3] = {0, 0, 0}, glass_fg[3] = {255, 255, 255};
  const std::uint8_t band_bg[3] = {14, 14, 22}, band_fg[3] = {240, 200, 60};
  const std::uint8_t border[3] = {12, 12, 20};

  for (int y = y0; y < y1; ++y) {
    std::uint8_t* row = rgba + static_cast<std::size_t>(y) * static_cast<std::size_t>(W) * 4;
    const std::int64_t v = static_cast<std::int64_t>(y) * kOne - p.bg.y;
    for (int x = 0; x < W; ++x) {
      std::uint8_t* px = row + x * 4;
      bg.sample(static_cast<std::int64_t>(x) * kOne - p.bg.x, v, px);
      px[3] = 255;
    }

    for (const Sprite& s : p.sprites) {
      const std::int64_t cy = overlap(static_cast<std::int64_t>(y) * kOne,
                                      static_cast<std::int64_t>(y + 1) * kOne, s.top, s.bottom);
      if (cy == 0) continue;
      const int xb = static_cast<int>(std::max<std::int64_t>(0, floor_div(s.left, kOne)));
      const int xe = static_cast<int>(std::min<std::int64_t>(W - 1, floor_div(s.right - 1, kOne)));
      const std::int64_t width16 = s.right - s.left;
      const std::int64_t height16 = s.bottom - s.top;
      for (int x = xb; x <= xe; ++x) {
        const std::int64_t cx = overlap(static_cast<std::int64_t>(x) * kOne,
                                        static_cast<std::int64_t>(x + 1) * kOne, s.left, s.right);
        if (cx == 0) continue;
        const std::int64_t a16 = (cx * cy) >> 16;  // coverage 0..65536
        int a = static_cast<int>((a16 * 255 + 32768) >> 16);
        a = div255_round(a * s.alpha);
        if (a == 0) continue;
        std::uint8_t color[3];
        if (s.tex < 0) {
          std::copy(s.color, s.color + 3, color);
        } else {
          const std::int64_t lu = static_cast<std::int64_t>(x) * kOne - s.left;
          const std::int64_t lv = static_cast<std::int64_t>(y) * kOne - s.top;
          const std::int64_t bw = static_cast<std::int64_t>(u) * kOne;
          if (lu < bw || lv < bw || width16 - lu <= bw || height16 - lv <= bw) {
            std::copy(border, border + 3, color);
          } else {
            tex_[static_cast<std::size_t>(s.tex)].sample(lu, lv, color);
          }
        }
        put(row + x * 4, color, a);
      }
    }

    if (p.hud) {
      if (y >= panel.y && y < panel.y + panel.h) {
        for (int x = panel.x; x < panel.x + panel.w && x < W; ++x) {
          put(row + x * 4, text_pixel(panel, u, x, y, cfg_.seed, 0) ? panel_fg : panel_bg, 255);
        }
      }
      if (y >= glass.y && y < glass.y + glass.h) {
        for (int x = glass.x; x < glass.x + glass.w && x < W; ++x) {
          put(row + x * 4, glass_bg, 140);
          if (text_pixel(glass, u, x, y, cfg_.seed, 10000)) put(row + x * 4, glass_fg, 210);
        }
      }
      if (y >= band.y && y < band.y + band.h) {
        const std::int64_t cell = 6 * static_cast<std::int64_t>(u) * kOne;
        const int ly = y - band.y - 2 * u;
        for (int x = 0; x < W; ++x) {
          bool on = false;
          if (ly >= 0 && ly < 7 * u) {
            const std::int64_t pos = static_cast<std::int64_t>(x) * kOne + p.band_shift;
            const std::int64_t index = floor_div(pos, cell);
            const int gx = static_cast<int>((pos - index * cell) >> 16) / u;
            if (gx <= 4) on = glyph_on(cfg_.seed, index + 20000, gx, ly / u);
          }
          put(row + x * 4, on ? band_fg : band_bg, 255);
        }
      }
    }

    if (p.flash > 0 || p.fade > 0) {
      const std::uint8_t white[3] = {255, 255, 255}, black[3] = {0, 0, 0};
      for (int x = 0; x < W; ++x) {
        if (p.flash > 0) put(row + x * 4, white, p.flash);
        if (p.fade > 0) put(row + x * 4, black, p.fade);
      }
    }
  }
}

}  // namespace tw::synth
