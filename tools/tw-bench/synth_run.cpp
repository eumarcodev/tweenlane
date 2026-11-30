#include <algorithm>
#include <charconv>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <memory>
#include <set>

#include "win_process.h"
#include "synth.h"
#include "synth_sha256.h"

#include <psapi.h>

namespace tw::synth {

namespace {

template <typename T>
bool parse_number(const std::string& text, T& value) {
  if (text.empty() || text[0] == '+') return false;
  const char* end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, value);
  return result.ec == std::errc() && result.ptr == end;
}

bool write_all(HANDLE h, const std::uint8_t* data, std::size_t size) {
  while (size > 0) {
    const DWORD chunk = size > (1u << 20) ? (1u << 20) : static_cast<DWORD>(size);
    DWORD written = 0;
    if (!WriteFile(h, data, chunk, &written, nullptr) || written == 0) return false;
    data += written;
    size -= written;
  }
  return true;
}

struct FileCloser {
  void operator()(std::FILE* f) const {
    if (f != nullptr) std::fclose(f);
  }
};

}  // namespace

std::string usage() {
  return
      "usage: tw-synth --scene S --width W --height H --fps N --frames N --out FILE|-\n"
      "                [--speed PX_PER_S] [--seed N] [--threads 1..4] [--info FILE] [--stats]\n"
      "\n"
      "Writes a deterministic synthetic clip as raw RGBA8 frames (alpha 255, no header).\n"
      "Pipe it to FFmpeg: tw-synth ... --out - | ffmpeg -f rawvideo -pixel_format rgba\n"
      "  -video_size WxH -framerate N -i - -c:v ffv1 clip.mkv\n"
      "\n"
      "  --scene   motion | occlusion | hud | cut | transparency\n"
      "  --width, --height   64 to 8192\n"
      "  --fps     1 to 1000. Frame k at 60 fps equals frame 2k at 120 fps byte for byte.\n"
      "  --frames  number of frames. For frame interpolation tests use an odd count: 2N+1\n"
      "            frames give N withheld frames, and the withheld frame itself is the ground\n"
      "            truth of the quality test.\n"
      "  --speed   background speed in px/s, 0 to 20000 (default 960); other layers use\n"
      "            multiples of it\n"
      "  --seed    changes every pattern (default 1)\n"
      "  --threads rows are split over this many threads, 1 to 4; the output does not depend\n"
      "            on it (default: the number of cores, at most 4)\n"
      "  --out     file, or - for stdout (binary). A closed pipe is an error exit.\n"
      "  --info    also write JSON ground truth: per frame the time as a rational, layer\n"
      "            offsets in 1/65536 px, the scene index (0 or 1 after a cut) and the cut flag,\n"
      "            and at the end the SHA-256 of all pixel data\n"
      "  --stats   print time per frame and peak memory to stderr\n";
}

bool parse_args(const std::vector<std::string>& args, Options& options, std::string& err) {
  options = Options{};
  SYSTEM_INFO system_info{};
  GetSystemInfo(&system_info);
  options.threads = static_cast<int>(
      std::clamp(system_info.dwNumberOfProcessors, 1ul, static_cast<unsigned long>(kMaxThreads)));
  std::set<std::string> seen;
  bool have_scene = false, have_out = false;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& name = args[i];
    if (name == "--help" || name == "-h") {
      options.help = true;
      return true;
    }
    if (name == "--stats") {
      options.stats = true;
      continue;
    }
    const bool known = name == "--scene" || name == "--width" || name == "--height" ||
                       name == "--fps" || name == "--frames" || name == "--speed" ||
                       name == "--seed" || name == "--threads" || name == "--out" ||
                       name == "--info";
    if (!known) {
      err = "unknown argument: " + name;
      return false;
    }
    if (!seen.insert(name).second) {
      err = "repeated argument: " + name;
      return false;
    }
    if (i + 1 >= args.size()) {
      err = "missing value for " + name;
      return false;
    }
    const std::string& value = args[++i];
    bool ok = true;
    if (name == "--scene") {
      const auto scene = parse_scene(value);
      ok = scene.has_value();
      if (ok) options.cfg.scene = *scene;
      have_scene = ok;
    } else if (name == "--width") {
      ok = parse_number(value, options.cfg.width);
    } else if (name == "--height") {
      ok = parse_number(value, options.cfg.height);
    } else if (name == "--fps") {
      ok = parse_number(value, options.cfg.fps);
    } else if (name == "--frames") {
      ok = parse_number(value, options.cfg.frames);
    } else if (name == "--speed") {
      ok = parse_number(value, options.cfg.speed);
    } else if (name == "--seed") {
      ok = parse_number(value, options.cfg.seed);
    } else if (name == "--threads") {
      ok = parse_number(value, options.threads) && options.threads >= 1 &&
           options.threads <= kMaxThreads;
    } else if (name == "--out") {
      options.out = value;
      ok = !value.empty();
      have_out = ok;
    } else {
      options.info = value;
      ok = !value.empty();
    }
    if (!ok) {
      err = "invalid value for " + name + ": " + value;
      return false;
    }
  }
  if (!have_scene) {
    err = "--scene is required";
    return false;
  }
  if (!have_out) {
    err = "--out is required";
    return false;
  }
  for (const char* required : {"--width", "--height", "--fps", "--frames"}) {
    if (!seen.count(required)) {
      err = std::string(required) + " is required";
      return false;
    }
  }
  err = validate(options.cfg);
  return err.empty();
}

int run(const Options& options, std::string& err, std::string* sha_hex) {
  const auto start = std::chrono::steady_clock::now();
  const Generator gen(options.cfg);
  std::vector<std::uint8_t> frame(gen.frame_bytes());

  Handle file;
  HANDLE dest = nullptr;
  if (options.out == "-") {
    dest = GetStdHandle(STD_OUTPUT_HANDLE);
    if (dest == nullptr || dest == INVALID_HANDLE_VALUE) {
      err = "stdout is not available";
      return 1;
    }
    if (GetFileType(dest) == FILE_TYPE_CHAR) {
      err = "refusing to write raw frames to a terminal; pipe them or use --out FILE";
      return 1;
    }
  } else {
    const auto wide = utf8_to_wide(options.out);
    if (!wide) {
      err = "the output path is not valid UTF-8";
      return 1;
    }
    file.reset(CreateFileW(wide->c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
      err = "cannot create " + options.out;
      return 1;
    }
    dest = file.get();
  }

  std::unique_ptr<std::FILE, FileCloser> info;
  if (!options.info.empty()) {
    const auto wide = utf8_to_wide(options.info);
    if (wide) {
      std::FILE* f = nullptr;
      if (_wfopen_s(&f, wide->c_str(), L"wb") == 0) info.reset(f);
    }
    if (!info) {
      err = "cannot create " + options.info;
      return 1;
    }
    const Config& c = options.cfg;
    std::fprintf(info.get(),
                 "{\"tool\":\"tw-synth\",\"scene\":\"%s\",\"width\":%d,\"height\":%d,\"fps\":%d,"
                 "\"frame_count\":%" PRId64 ",\"speed_px_s\":%" PRId64
                 ",\"seed\":%u,\"pixel_format\":\"rgba8\",\"layer_unit\":\"1/65536 px\","
                 "\"layer_names\":[",
                 scene_name(c.scene), c.width, c.height, c.fps, c.frames, c.speed, c.seed);
    const auto names = layer_names(c.scene);
    for (std::size_t i = 0; i < names.size(); ++i) {
      std::fprintf(info.get(), "%s\"%.*s\"", i ? "," : "", static_cast<int>(names[i].size()),
                   names[i].data());
    }
    std::fprintf(info.get(), "],\"frames\":[");
  }

  Sha256 sha;
  if (!sha.ok()) {
    err = "SHA-256 is not available";
    return 1;
  }
  for (std::int64_t k = 0; k < options.cfg.frames; ++k) {
    gen.render(k, frame.data(), options.threads);
    if (!sha.update(frame.data(), frame.size())) {
      err = "SHA-256 failed";
      return 1;
    }
    if (!write_all(dest, frame.data(), frame.size())) {
      err = "write failed (closed pipe or full disk) at frame " + std::to_string(k);
      return 1;
    }
    if (info) {
      const FrameInfo fi = gen.info(k);
      std::fprintf(info.get(),
                   "%s{\"k\":%" PRId64 ",\"time\":{\"num\":%" PRId64 ",\"den\":%" PRId64
                   "},\"scene_index\":%d,\"cut\":%s,\"layers\":[",
                   k ? "," : "", fi.k, fi.time_num, fi.time_den, fi.scene_index,
                   fi.cut ? "true" : "false");
      for (std::size_t i = 0; i < fi.layers.size(); ++i) {
        std::fprintf(info.get(), "%s[%" PRId64 ",%" PRId64 "]", i ? "," : "", fi.layers[i].x,
                     fi.layers[i].y);
      }
      std::fprintf(info.get(), "]}");
    }
  }
  const std::string digest = sha.finish_hex();
  if (digest.empty()) {
    err = "SHA-256 failed";
    return 1;
  }
  if (info) {
    std::fprintf(info.get(), "],\"sha256\":\"%s\"}\n", digest.c_str());
    if (std::fflush(info.get()) != 0 || std::ferror(info.get())) {
      err = "write to the info file failed";
      return 1;
    }
  }
  if (sha_hex != nullptr) *sha_hex = digest;

  if (options.stats) {
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
    std::fprintf(stderr, "%" PRId64 " frames in %.3f s: %.1f ms per frame, peak working set %.1f MB\n",
                 options.cfg.frames, seconds,
                 seconds * 1000.0 / static_cast<double>(options.cfg.frames),
                 static_cast<double>(counters.PeakWorkingSetSize) / (1024.0 * 1024.0));
  }
  return 0;
}

}  // namespace tw::synth
