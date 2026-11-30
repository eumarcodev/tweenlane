#include "bench_quality.h"

#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <numeric>
#include <vector>

#include "bench_pipe.h"
#include "reader.h"
#include "sha256.h"
#include "vram.h"

namespace tw::bench {

namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;

std::string hash_file(const std::wstring& path, Monitor& monitor) {
  const Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
  if (!file) throw ExitError(kExitInput, "cannot open the clip");
  Sha256 sha;
  std::vector<uint8_t> block(1u << 20);
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(file.get(), block.data(), static_cast<DWORD>(block.size()), &got, nullptr)) {
      throw ExitError(kExitInput, "cannot read the clip");
    }
    if (got == 0) break;
    if (!sha.update(block.data(), got)) throw ExitError(kExitFailed, "SHA-256 failed");
    monitor.beat();
  }
  const std::string hex = sha.finish_hex();
  if (hex.empty()) throw ExitError(kExitFailed, "SHA-256 failed");
  return hex;
}

// Counting the packets reads the whole file, which may take longer than the limit of tw-guard.
VideoInfo probe(const std::wstring& ffprobe, const std::wstring& clip, Monitor& monitor) {
  std::string error;
  auto result = std::async(std::launch::async, [&] {
    return probe_video(ffprobe, clip, std::chrono::seconds(120), &error);
  });
  while (result.wait_for(milliseconds(200)) != std::future_status::ready) monitor.beat();
  const std::optional<VideoInfo> info = result.get();
  if (!info) throw ExitError(kExitInput, "ffprobe: " + error);
  return *info;
}

// The duration that the header of the file announces, in seconds. Negative if it does not.
double header_duration(const std::wstring& ffprobe, const std::wstring& clip) {
  FramePool bytes(1, 1);
  PipeReaderOptions options;
  options.program = ffprobe;
  options.args = {L"-v", L"error", L"-show_entries", L"format=duration", L"-of",
                  L"default=noprint_wrappers=1:nokey=1", clip};
  std::string error;
  const auto reader = PipeReader::start(options, bytes, &error);
  if (!reader) throw ExitError(kExitInput, "ffprobe: " + error);
  std::string text;
  for (;;) {
    Frame byte;
    const ReadResult r = reader->read_frame(&byte);
    if (r.status == ReadStatus::kEnd) break;
    if (r.status != ReadStatus::kFrame) throw ExitError(kExitInput, "ffprobe: " + r.detail);
    text += static_cast<char>(*byte.data());
  }
  char* end = nullptr;
  const double seconds = std::strtod(text.c_str(), &end);
  return end != text.c_str() ? seconds : -1;
}

class QualityRun {
 public:
  explicit QualityRun(const QualityOptions& options)
      : o_(options), gpu_(options.warp), monitor_(gpu_, options) {}

  // Writes the clip and returns the text of run.json.
  std::string run(const fs::path& video) {
    monitor_.beat();
    const auto ffmpeg = find_executable(L"ffmpeg");
    const auto ffprobe = find_executable(L"ffprobe");
    if (!ffmpeg || !ffprobe) throw ExitError(kExitInput, "ffmpeg and ffprobe must be on PATH");
    const std::string sha = hash_file(o_.clip, monitor_);
    info_ = probe(*ffprobe, o_.clip, monitor_);
    check_clip(header_duration(*ffprobe, o_.clip));
    if (fps_num_ == 0) set_rate();
    open();

    // Half of the limit for the triplets; the buffers below and those of the GPU are the rest.
    FramePool pool(rgba_frame_bytes(info_.width, info_.height), 4);
    PipeReaderOptions options;
    options.program = *ffmpeg;
    options.args = ffmpeg_rawvideo_args(o_.clip);
    options.timeout = milliseconds(20000);
    options.expect_frames = info_.frames;
    std::string error;
    const auto reader = PipeReader::start(options, pool, &error);
    if (!reader) throw ExitError(kExitInput, "cannot start ffmpeg: " + error);
    TripletSplitter splitter(*reader);
    PipeWriter writer(*ffmpeg, encoder_args(video));
    std::vector<uint8_t> tween(pool.frame_bytes());
    SplitResult split;
    for (Triplet triplet;;) {
      split = splitter.next(&triplet);
      if (split.status != SplitStatus::kTriplet) break;
      // B of one pair is A of the next: only the first A is fed apart.
      if (triplet.index == 0) feed(0, triplet.a, false);
      const bool cut = o_.discontinuities.contains(triplet.index);
      feed(triplet.index + 1, triplet.b, cut);
      const bool ok = take(triplet.index, tween);
      writer.write(ok ? tween.data() : triplet.a.data(), tween.size());
      monitor_.beat();
    }
    check_end(*reader, splitter, split);
    writer.finish([this] { monitor_.beat(); });
    must(tw_close(session_), "tw_close", device());
    monitor_.stop();
    return report(sha);
  }

 private:
  ID3D12Device* device() const { return gpu_.device.Get(); }

  // ffmpeg ends with code 0 on a Matroska file that was cut short, and the number of packets is
  // then that of the part which is left. The header still has the original duration.
  void check_clip(double duration) const {
    const double frames = duration * info_.fps_num / info_.fps_den;
    if (duration < 0) throw ExitError(kExitInput, "the clip has no duration in its header");
    if (std::abs(frames - static_cast<double>(info_.frames)) > 0.5) {
      throw ExitError(kExitInput, "the clip has " + std::to_string(info_.frames) +
                                      " frames, but its header announces " +
                                      std::to_string(frames) + ": truncated?");
    }
    if (info_.frames < 3 || info_.frames % 2 == 0) {
      throw ExitError(kExitInput, "the clip needs an odd number of frames, 3 or more");
    }
  }

  void check_end(const PipeReader& reader, const TripletSplitter& splitter,
                 const SplitResult& split) const {
    if (split.status == SplitStatus::kFailed) {
      throw ExitError(kExitInput, "reading the clip: " + split.failure.detail + ": " +
                                      reader.stderr_tail());
    }
    // Damage makes ffmpeg complain, but not always fail. Its output is collected by a thread, so
    // the end of it may be a moment behind.
    Sleep(100);
    if (const std::string said = reader.stderr_tail(); !said.empty()) {
      throw ExitError(kExitInput, "ffmpeg complained about the clip: " + said);
    }
    if (splitter.dropped_truth() != 0 || splitter.triplets() != info_.frames / 2 ||
        frames_.size() != splitter.triplets()) {
      throw ExitError(kExitFailed, "the number of pairs is wrong");
    }
  }

  void set_rate() {
    fps_num_ = o_.fps_num != 0 ? o_.fps_num : info_.fps_num;
    fps_den_ = o_.fps_num != 0 ? o_.fps_den : static_cast<uint64_t>(info_.fps_den) * 2;
    const uint64_t divisor = std::gcd(fps_num_, fps_den_);
    fps_num_ /= divisor;
    fps_den_ /= divisor;
  }

  // Of picture k, on the virtual clock.
  int64_t time_of(uint64_t k) const {
    const uint64_t units = k * fps_den_;  // in 1/fps_num seconds
    return static_cast<int64_t>(units / fps_num_ * 1'000'000'000 +
                                units % fps_num_ * 1'000'000'000 / fps_num_);
  }

  void open() {
    // 1 input, 7 textures of the session.
    monitor_.check_budget(static_cast<uint64_t>(info_.width) * info_.height * 4 * 8);
    tw_setup setup = {};
    setup.size = sizeof(setup);
    setup.width = info_.width;
    setup.height = info_.height;
    setup.format = TW_FORMAT_RGBA8;
    setup.color = TW_COLOR_SDR_BT709;
    setup.engine = o_.engine;
    setup.device = device();
    setup.interval_ns = time_of(1);
    setup.delay_ns = 1'000'000'000;
    must(tw_open(&setup, &session_), "tw_open", device());
    input_ = gpu_.make_texture(info_.width, info_.height, TW_FORMAT_RGBA8);
  }

  std::vector<std::wstring> encoder_args(const fs::path& video) const {
    const std::wstring size = std::to_wstring(info_.width) + L"x" + std::to_wstring(info_.height);
    const std::wstring rate = std::to_wstring(fps_num_) + L"/" + std::to_wstring(fps_den_);
    return {L"-v",     L"error", L"-y",       L"-f",       L"rawvideo", L"-pixel_format",
            L"rgba",   L"-s",    size,        L"-r",       rate,        L"-i",
            L"pipe:0", L"-c:v",  L"ffv1",     L"-level",   L"3",        L"-g",
            L"1",      L"-threads", L"4",     L"-pix_fmt", L"bgra",     video.wstring()};
  }

  uint64_t pairs() const {
    tw_stats s = {};
    s.size = sizeof(s);
    must(tw_stats_read(session_, &s), "tw_stats_read", device());
    return s.pairs;
  }

  // Feeds picture k (source frame 2k) and waits for the GPU to end everything.
  void feed(uint64_t k, const Frame& frame, bool discontinuity) {
    if (o_.test_remove_at != 0 && k == o_.test_remove_at) {
      ComPtr<ID3D12Device5> device5;
      must(gpu_.device.As(&device5), "ID3D12Device5");
      device5->RemoveDevice();
    }
    gpu_.upload(input_.Get(), frame.data());
    tw_picture picture = {};
    picture.size = sizeof(picture);
    picture.flags = discontinuity ? TW_PICTURE_DISCONTINUITY : 0;
    picture.texture = input_.Get();
    picture.ready_fence = gpu_.fence.Get();
    picture.ready_value = gpu_.fence_value;
    picture.time_ns = time_of(k);
    picture.id = k;
    tw_release release = {};
    release.size = sizeof(release);
    const uint64_t before = pairs();
    must(tw_feed(session_, &picture, &release), "tw_feed", device());
    const uint64_t value = release.value + (pairs() - before);
    wait_fence(device(), release.fence, value, [this] { monitor_.beat(); });
    if (k == 0) {
      tw_tween none = {};
      none.size = sizeof(none);
      if (tw_take(session_, 0, &none) != TW_HOLD || none.reason != TW_REASON_FIRST) {
        throw_failure("the first picture did not give the hold it should", device());
      }
    }
  }

  // Takes the result of pair k. True: the tween is in `bytes`. False: hold.
  bool take(uint64_t k, std::vector<uint8_t>& bytes) {
    tw_tween tween = {};
    tween.size = sizeof(tween);
    const tw_status status = tw_take(session_, time_of(k + 1), &tween);
    if ((status != TW_OK && status != TW_HOLD) || tween.a_id != k || tween.b_id != k + 1 ||
        tween.reason == TW_REASON_LATE || tween.reason == TW_REASON_BUSY) {
      throw_failure("pair " + std::to_string(k) + ": tw_take returned " + std::to_string(status) +
                        ", reason " + reason_name(tween.reason),
                    device());
    }
    frames_.push_back(tween.reason);
    if (status == TW_HOLD) return false;
    gpu_.download(tween.texture, bytes.data());
    must(tw_give_back(session_, &tween, nullptr, 0), "tw_give_back", device());
    return true;
  }

  std::string report(const std::string& sha) const {
    Json j;
    j.open().field("schema", 1).field("kind", "quality").field("engine", engine_name(o_.engine));
    j.key("engine_options").open().close();
    j.field("width", info_.width).field("height", info_.height);
    j.key("source_fps").open().field("num", fps_num_).field("den", fps_den_).close();
    j.key("clip").open().field("name", file_name(o_.clip)).field("sha256", sha).close();
    j.field("pairs", frames_.size()).key("frames").open('[');
    for (size_t k = 0; k < frames_.size(); ++k) {
      j.open().field("k", k).field("status", frames_[k] == TW_REASON_NONE ? "ok" : "hold");
      j.field("reason", reason_name(frames_[k])).close();
    }
    j.close(']');
    write_origin(j, gpu_, o_);
    j.close();
    return j.text() + "\n";
  }

  const QualityOptions& o_;
  Gpu gpu_;
  Monitor monitor_;
  VideoInfo info_;
  uint64_t fps_num_ = 0, fps_den_ = 0;
  ComPtr<ID3D12Resource> input_;
  tw_session* session_ = nullptr;  // left open after an error: the process ends
  std::vector<uint32_t> frames_;   // the reason of each pair
};

}  // namespace

void run_quality(const QualityOptions& options) {
  const fs::path dir = options.out_dir;
  const fs::path video = dir / L"generated.mkv";
  const fs::path json = dir / L"run.json";
  std::error_code ignored;
  fs::create_directories(dir, ignored);
  if (fs::equivalent(options.clip, video, ignored)) {
    throw ExitError(kExitUsage, "the clip is the file that would be written");
  }
  // What an earlier run left must not pass for the result of this one.
  fs::remove(json, ignored);
  fs::remove(video, ignored);
  if (fs::exists(json) || fs::exists(video)) {
    throw ExitError(kExitFailed, "cannot remove the result of an earlier run");
  }
  std::string text;
  try {
    QualityRun run(options);
    text = run.run(video);
  } catch (...) {
    fs::remove(video, ignored);
    throw;
  }
  write_file(json.wstring(), text);
}

}  // namespace tw::bench
