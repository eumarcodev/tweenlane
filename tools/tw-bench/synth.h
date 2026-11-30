#ifndef TWEENLANE_TOOLS_TW_BENCH_SYNTH_H
#define TWEENLANE_TOOLS_TW_BENCH_SYNTH_H

// Deterministic synthetic video generator.
//
// Every pixel is computed with integers only (16.16 fixed point, 64-bit intermediates, explicit
// floor division), so the output is the same on every machine, build type and thread count.
// Positions are pure functions of the time t = k / fps kept as a rational: frame k at 60 fps is
// byte-identical to frame 2k at 120 fps. Frames are RGBA8 with alpha 255.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tw::synth {

enum class Scene { Motion, Occlusion, Hud, Cut, Transparency };

const char* scene_name(Scene scene);
std::optional<Scene> parse_scene(std::string_view name);
// Names of the layers reported per frame, in the order of FrameInfo::layers.
std::vector<std::string_view> layer_names(Scene scene);

inline constexpr int kMaxThreads = 4;
inline constexpr int kMinSize = 64;
inline constexpr int kMaxSize = 8192;
inline constexpr int kMaxFps = 1000;
inline constexpr std::int64_t kMaxFrames = 100000000;
inline constexpr std::int64_t kMaxSpeed = 20000;  // px/s

// The hard cut of the "cut" scene happens at t = kCutNum / kCutDen seconds: the first frame with
// k / fps >= t is the first frame of the new scene. The time lies strictly between two frames at
// 30, 60, 120 and 240 fps, so the same clip cuts at the same moment at each of them.
inline constexpr std::int64_t kCutNum = 241;
inline constexpr std::int64_t kCutDen = 960;

struct Config {
  Scene scene = Scene::Motion;
  int width = 0;
  int height = 0;
  int fps = 0;
  std::int64_t frames = 0;
  std::int64_t speed = 960;  // px/s of the background (other layers use multiples of it)
  std::uint32_t seed = 1;
};

// Empty string if the configuration is valid, otherwise the reason.
std::string validate(const Config& cfg);

// Displacement of one layer in 1/65536 px, in the 16.16 format. All layers are expressed this way.
struct Layer {
  std::int64_t x = 0;
  std::int64_t y = 0;
};

struct FrameInfo {
  std::int64_t k = 0;
  std::int64_t time_num = 0;  // time = time_num / time_den seconds, reduced
  std::int64_t time_den = 1;
  int scene_index = 0;  // 0, or 1 after the hard cut of the "cut" scene
  bool cut = false;     // true on the first frame after the cut
  // Background: content displacement from t = 0 (content moves right when x grows). Moving
  // objects: top-left corner. HUD scene: scrolling band content displacement. Transparency:
  // particles and rain report the base displacement of speed 1x (each one moves at a multiple).
  std::vector<Layer> layers;
};

struct Rect16 {  // 16.16 fixed point pixel coordinates, right and bottom exclusive
  std::int64_t left = 0, top = 0, right = 0, bottom = 0;
};

struct IRect {
  int x = 0, y = 0, w = 0, h = 0;
};

// Layout of the HUD scene (static opaque panel, static semi-transparent panel, scrolling band).
IRect hud_opaque_panel(const Config& cfg);
IRect hud_glass_panel(const Config& cfg);
IRect hud_band(const Config& cfg);

class Texture;

class Generator {
 public:
  explicit Generator(const Config& cfg);  // cfg must be valid
  ~Generator();
  Generator(const Generator&) = delete;
  Generator& operator=(const Generator&) = delete;

  const Config& config() const { return cfg_; }
  std::size_t frame_bytes() const {
    return static_cast<std::size_t>(cfg_.width) * static_cast<std::size_t>(cfg_.height) * 4;
  }

  // Renders frame k (k >= 0) into rgba, which holds frame_bytes() bytes. Rows are split over
  // `threads` threads (1 to kMaxThreads); the result does not depend on it.
  void render(std::int64_t k, std::uint8_t* rgba, int threads) const;

  FrameInfo info(std::int64_t k) const;

  // Rectangles of the opaque moving objects at frame k, in draw order (back to front).
  std::vector<Rect16> object_rects(std::int64_t k) const;

  // Texture sample of the background at 16.16 pixel coordinates, for tests.
  void sample_background(std::int64_t u, std::int64_t v, std::uint8_t* rgb) const;

 private:
  struct Plan;
  struct Sprite;
  struct Particle;
  Plan plan(std::int64_t k) const;
  void render_rows(const Plan& plan, std::uint8_t* rgba, int y0, int y1) const;

  Config cfg_;
  int unit_;  // pixels per design unit: max(1, height / 180)
  std::vector<Texture> tex_;
  std::vector<Particle> particles_;
  std::vector<Particle> rain_;
};

// Arithmetic helpers, public so the tests can check them.
std::int64_t floor_div(std::int64_t a, std::int64_t b);  // b > 0 or b < 0, never 0
std::int64_t floor_mod(std::int64_t a, std::int64_t b);  // result has the sign of b
// floor(speed * num / den * 65536 * k / fps) in one exact division. den > 0.
std::int64_t displacement(std::int64_t speed, std::int64_t num, std::int64_t den, std::int64_t k,
                          int fps);
// round(dst * (255 - alpha) / 255 + src * alpha / 255), exact at alpha 0 and 255.
std::uint8_t blend_channel(std::uint8_t dst, std::uint8_t src, std::uint8_t alpha);

// Command line.
struct Options {
  Config cfg;
  std::string out;   // file path or "-" for stdout
  std::string info;  // file path, empty for none
  int threads = 1;
  bool help = false;
  bool stats = false;
};

// Parses arguments (without the program name, UTF-8). On failure returns false and sets err.
bool parse_args(const std::vector<std::string>& args, Options& options, std::string& err);
std::string usage();

// Generates the clip. Returns 0 on success, 1 on an I/O error (err says which). A broken pipe on
// stdout is an I/O error. `sha_hex` receives the SHA-256 of all pixel data if not null.
int run(const Options& options, std::string& err, std::string* sha_hex);

}  // namespace tw::synth

#endif  // TWEENLANE_TOOLS_TW_BENCH_SYNTH_H
