#include "timing.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <thread>

#include "bench_pacer.h"
#include "core/session.h"
#include "synth.h"
#include "vram.h"

namespace tw::bench {

namespace {

constexpr uint32_t kTextures = 8;
constexpr size_t kMaxPictures = 10'000'000;

// Waits for fences on a thread of its own and stamps the moment it woke up.
class Stamper {
 public:
  Stamper() : stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), stamped_(new_event()) {
    for (Handle& e : events_) e.reset(new_event().release());
    thread_ = std::thread([this] { loop(); });
    SetThreadPriority(thread_.native_handle(), THREAD_PRIORITY_TIME_CRITICAL);
  }
  ~Stamper() {
    SetEvent(stop_.get());
    thread_.join();
  }

  // The values must grow, with at most kSlots not stamped yet: the session has one pair in flight.
  HRESULT arm(ID3D12Fence* fence, uint64_t value) {
    return fence->SetEventOnCompletion(value, events_[armed_++ % kSlots].get());
  }
  HANDLE stamped() const { return stamped_.get(); }
  // The next stamp, if there is one, in QPC ticks.
  bool pop(int64_t& ticks) {
    if (read_ == done_.load(std::memory_order_acquire)) return false;
    ticks = stamps_[read_++ % kSlots];
    return true;
  }

 private:
  static constexpr size_t kSlots = 8;
  static Handle new_event() { return Handle(CreateEventW(nullptr, FALSE, FALSE, nullptr)); }
  void loop() {
    for (size_t n = 0;; ++n) {
      const HANDLE handles[] = {events_[n % kSlots].get(), stop_.get()};
      if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0) return;
      stamps_[n % kSlots] = qpc();
      done_.store(n + 1, std::memory_order_release);
      SetEvent(stamped_.get());
    }
  }

  Handle stop_, stamped_;
  Handle events_[kSlots];
  int64_t stamps_[kSlots] = {};
  size_t armed_ = 0, read_ = 0;  // of the main thread
  std::atomic<size_t> done_ = 0;
  std::thread thread_;
};

// The clock of the run: QPC, a high-resolution timer and the event of the stamper.
class RunClock {
 public:
  explicit RunClock(HANDLE event)
      : event_(event),
        timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_ALL_ACCESS)) {
    if (!timer_) throw ExitError(kExitFailed, "no high-resolution timer");
  }
  int64_t now() const { return qpc_ns(qpc()); }
  bool wait(int64_t until) {
    LARGE_INTEGER due;
    due.QuadPart = -std::max<int64_t>((until - now() + 99) / 100, 1);
    if (!SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) {
      throw ExitError(kExitFailed, "SetWaitableTimer failed");
    }
    const HANDLE handles[] = {event_, timer_.get()};
    const DWORD result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (result > WAIT_OBJECT_0 + 1) throw ExitError(kExitFailed, "waiting failed");
    return result == WAIT_OBJECT_0;
  }

 private:
  HANDLE event_;
  Handle timer_;
};

// BT.709, limited range, 8 bits. The content only has to move; exactness is not needed here.
void rgba_to_nv12(const uint8_t* rgba, uint32_t width, uint32_t height, uint8_t* out) {
  const auto pixel = [&](uint32_t x, uint32_t y) {
    return rgba + (static_cast<size_t>(y) * width + x) * 4;
  };
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const uint8_t* p = pixel(x, y);
      *out++ = static_cast<uint8_t>(16 + (47 * p[0] + 157 * p[1] + 16 * p[2] + 128) / 256);
    }
  }
  for (uint32_t y = 0; y < height; y += 2) {
    for (uint32_t x = 0; x < width; x += 2) {
      int r = 0, g = 0, b = 0;
      for (const uint8_t* p : {pixel(x, y), pixel(x + 1, y), pixel(x, y + 1), pixel(x + 1, y + 1)}) {
        r += p[0];
        g += p[1];
        b += p[2];
      }
      *out++ = static_cast<uint8_t>(128 + (-26 * r - 86 * g + 112 * b) / 1024);
      *out++ = static_cast<uint8_t>(128 + (112 * r - 102 * g - 10 * b) / 1024);
    }
  }
}

class TimingRun {
 public:
  TimingRun(const TimingOptions& options, TimingResult& result)
      : o_(options), result_(result), gpu_(options.warp), monitor_(gpu_, options) {}

  std::string run() {
    monitor_.beat();
    monitor_.measure_before();
    preload();
    open();
    measure();
    tw_stats totals = {};
    totals.size = sizeof(totals);
    must(tw_stats_read(session_, &totals), "tw_stats_read", device());
    const uint64_t session_bytes = totals.vram_bytes + tw::engine_bytes(session_);
    must(tw_close(session_), "tw_close", device());
    monitor_.stop();
    return report(totals, session_bytes);
  }

 private:
  ID3D12Device* device() const { return gpu_.device.Get(); }
  uint64_t rate() const { return o_.rate == 0 ? 60 : o_.rate; }

  void preload() {
    synth::Config config;
    config.scene = synth::Scene::Motion;
    config.width = static_cast<int>(o_.width);
    config.height = static_cast<int>(o_.height);
    config.fps = static_cast<int>(rate());
    config.frames = kTextures;
    if (const std::string error = synth::validate(config); !error.empty()) {
      throw ExitError(kExitUsage, error);
    }
    const synth::Generator generator(config);
    std::vector<uint8_t> rgba(generator.frame_bytes());
    std::vector<uint8_t> nv12;
    if (o_.format == TW_FORMAT_NV12) nv12.resize(rgba.size() / 8 * 3);
    const uint64_t bytes = o_.format == TW_FORMAT_NV12 ? nv12.size() : rgba.size();
    monitor_.check_budget(bytes * kTextures);
    for (uint32_t i = 0; i < kTextures; ++i) {
      generator.render(i, rgba.data(), 4);
      if (!nv12.empty()) rgba_to_nv12(rgba.data(), o_.width, o_.height, nv12.data());
      textures_.push_back(gpu_.make_texture(o_.width, o_.height, o_.format));
      gpu_.upload(textures_.back().Get(), nv12.empty() ? rgba.data() : nv12.data());
      monitor_.beat();
    }
  }

  void open() {
    interval_ = static_cast<int64_t>(1'000'000'000 / rate());
    if (o_.rate == 0) {
      delay_ = 1'000'000'000;  // nothing is late in max mode
    } else if (o_.delay_ns >= 0) {
      delay_ = o_.delay_ns;
    } else {
      delay_ = interval_ / 2 + (o_.rate <= 30 ? 10'000'000 : 8'300'000);
    }
    tw_setup setup = {};
    setup.size = sizeof(setup);
    setup.width = o_.width;
    setup.height = o_.height;
    setup.format = o_.format;
    setup.color = TW_COLOR_SDR_BT709;
    setup.engine = o_.engine;
    setup.device = device();
    setup.interval_ns = interval_;
    setup.delay_ns = delay_;
    if (o_.engine_factory) {
      must(tw::open_session(&setup, o_.engine_factory(setup, device()), &session_), "open_session",
           device());
    } else {
      open_session(setup, o_, &session_);
    }
    queue_ = tw::session_queue(session_);
    must(queue_->GetTimestampFrequency(&frequency_), "GetTimestampFrequency", device());
  }

  // Picture k: the textures go 0 1 ... 7 6 ... 1 0 1 ..., so the content moves one step each time.
  ID3D12Resource* texture(uint64_t k) const {
    const uint64_t step = k % (2 * (kTextures - 1));
    return textures_[static_cast<size_t>(step < kTextures ? step : 2 * (kTextures - 1) - step)]
        .Get();
  }

  uint64_t pairs() const {
    tw_stats s = {};
    s.size = sizeof(s);
    must(tw_stats_read(session_, &s), "tw_stats_read", device());
    return s.pairs;
  }

  void feed(uint64_t k, int64_t time, int64_t deadline) {
    if (o_.test_remove_at != 0 && k == o_.test_remove_at) {
      ComPtr<ID3D12Device5> device5;
      must(gpu_.device.As(&device5), "ID3D12Device5");
      device5->RemoveDevice();
    }
    result_.samples.emplace_back();
    feed_start_.push_back(0);
    tw_picture picture = {};
    picture.size = sizeof(picture);
    picture.texture = texture(k);
    picture.ready_fence = gpu_.fence.Get();
    picture.ready_value = gpu_.fence_value;
    picture.time_ns = time;
    picture.id = k;
    tw_release release = {};
    release.size = sizeof(release);
    const int64_t start = qpc();
    const tw_status status = tw_feed(session_, &picture, &release);
    const int64_t end = qpc();
    if (status == TW_OK) {
      // Armed before anything else: the GPU is already working. A picture with no pair uses one
      // value less, and then this wait would end with the copy of the next picture, so the count
      // of pairs is read first. It is a copy of a few counters.
      const uint64_t total = pairs();
      if (total != pairs_) {
        pairs_ = total;
        const uint64_t value = release.value + 1;
        must(stamper_.arm(release.fence, value), "SetEventOnCompletion", device());
        in_flight_.push_back({k, value});
      }
    } else if (status != TW_FULL) {
      must(status, "tw_feed", device());
    }
    TimingSample& s = result_.samples.back();
    feed_start_.back() = start;
    s.fed = status == TW_OK;
    s.feed_cpu = qpc_ns(end - start);
    if (o_.rate != 0) s.feed_lateness = std::max<int64_t>(qpc_ns(start) - deadline, 0);
    if (in_flight_.empty()) take_all();
    monitor_.beat();
  }

  void on_stamp() {
    int64_t ticks = 0;
    while (stamper_.pop(ticks)) {
      if (in_flight_.empty()) throw ExitError(kExitFailed, "a stamp without a pair");
      const InFlight pair = in_flight_.front();
      in_flight_.pop_front();
      const size_t k = static_cast<size_t>(pair.k);
      result_.samples[k].feed_to_ready = qpc_ns(ticks - feed_start_[k]);
      last_stamped_ = pair;
    }
    // Only when nothing is in flight: a take in the middle could drop a late tween before its
    // timestamps exist, and the slowest pairs would be missing from the GPU times.
    if (in_flight_.empty()) take_all();
  }

  void take_all() {
    for (;;) {
      tw_tween tween = {};
      tween.size = sizeof(tween);
      const int64_t now = o_.rate == 0 ? 0 : qpc_ns(qpc()) - origin_;
      const int64_t start = qpc();
      const tw_status status = tw_take(session_, now, &tween);
      const int64_t end = qpc();
      if (status == TW_EMPTY) return;
      if (status != TW_OK && status != TW_HOLD) {
        throw_failure("tw_take returned " + std::to_string(status), device());
      }
      const size_t k = static_cast<size_t>(tween.b_id);
      TimingSample& s = result_.samples.at(k);
      s.take_cpu = qpc_ns(end - start);
      s.ok = status == TW_OK;
      s.reason = tween.reason;
      if (status == TW_OK || tween.reason == TW_REASON_LATE) {
        // The wait was armed for the value the library says is the one of this pair.
        if (last_stamped_.k != tween.b_id || last_stamped_.value != tween.ready_value) {
          throw ExitError(kExitFailed, "the fence value that was measured is not the tween's");
        }
      }
      if (status == TW_OK) {
        must(tw_give_back(session_, &tween, nullptr, 0), "tw_give_back", device());
      }
      tw::PairTicks ticks;
      if (!tw::last_ticks(session_, ticks)) continue;
      if (tween.gpu_ns != 0) s.gpu = static_cast<int64_t>(tween.gpu_ns);  // 0: not available
      s.copy = static_cast<int64_t>(tw::ticks_to_ns(ticks.copy_begin, ticks.copy_end, frequency_));
      uint64_t gpu_now = 0;
      uint64_t cpu_now = 0;
      must(queue_->GetClockCalibration(&gpu_now, &cpu_now), "GetClockCalibration", device());
      const auto since_feed = [&](uint64_t tick) {
        const int64_t ago = tick <= gpu_now
                                ? static_cast<int64_t>(tw::ticks_to_ns(tick, gpu_now, frequency_))
                                : -static_cast<int64_t>(tw::ticks_to_ns(gpu_now, tick, frequency_));
        return qpc_ns(static_cast<int64_t>(cpu_now) - feed_start_[k]) - ago;
      };
      s.feed_to_copy_begin = since_feed(ticks.copy_begin);
      s.feed_to_gpu_end = since_feed(ticks.end);
    }
  }

  // Until no pair is in flight.
  void drain(RunClock& clock) {
    const int64_t limit = clock.now() + 5'000'000'000;
    while (!in_flight_.empty()) {
      if (clock.wait(std::min(limit, clock.now() + 100'000'000))) on_stamp();
      if (clock.now() > limit) throw_failure("a pair did not finish in 5 s", device());
      monitor_.beat();
    }
  }

  void measure() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    RunClock clock(stamper_.stamped());
    const double per_second = o_.rate == 0 ? 4000.0 : static_cast<double>(o_.rate);
    const double expected = (o_.seconds + o_.warmup) * per_second + 2;
    if (expected > static_cast<double>(kMaxPictures)) throw ExitError(kExitUsage, "too many pairs");
    result_.samples.reserve(static_cast<size_t>(expected));
    feed_start_.reserve(static_cast<size_t>(expected));
    const int64_t warmup_ns = static_cast<int64_t>(o_.warmup * 1e9);
    const int64_t total_ns = warmup_ns + static_cast<int64_t>(o_.seconds * 1e9);
    origin_ = clock.now() + 20'000'000;
    bool measuring = false;
    for (uint64_t k = 0;; ++k) {
      int64_t deadline = origin_;
      int64_t since = 0;
      if (o_.rate != 0) {
        deadline = deadline_ns(origin_, k, o_.rate);
        since = deadline - origin_;
      } else {
        since = clock.now() - origin_;
      }
      // Picture 0 makes no pair, so the pairs of S seconds at a rate R are R * S exactly.
      if (o_.rate != 0 ? since > total_ns : since >= total_ns) break;
      const bool measured = o_.rate != 0 ? k > 0 && since > warmup_ns : k > 0 && since >= warmup_ns;
      if (measured && !measuring) {
        measuring = true;
        result_.first_measured = static_cast<size_t>(k);
        monitor_.begin_measuring();
      }
      if (o_.rate != 0) wait_until(clock, deadline, [this] { on_stamp(); });
      feed(k, deadline_ns(0, k, rate()), deadline);
      if (o_.rate == 0) drain(clock);
    }
    if (!measuring) throw ExitError(kExitUsage, "no pair was measured");
    monitor_.end_measuring();
    drain(clock);
    take_all();
    result_.expected_pairs =
        o_.rate != 0 ? static_cast<uint64_t>(std::llround(o_.seconds * o_.rate))
                     : result_.samples.size() - result_.first_measured;
  }

  std::string report(const tw_stats& totals, uint64_t session_bytes) const {
    Json j;
    j.open().field("schema", 1).field("kind", "timing");
    j.field("engine", o_.engine_factory ? "test" : engine_name(o_.engine));
    write_engine_options(j, o_);
    j.field("format", o_.format == TW_FORMAT_NV12 ? "nv12" : "rgba8");
    j.field("width", o_.width).field("height", o_.height);
    j.key("rate");
    if (o_.rate == 0) {
      j.null();
    } else {
      j.value(o_.rate);
    }
    j.field("mode", o_.rate == 0 ? "max" : "paced").field("load", "free");
    const std::string invalid = invalid_reason(result_);
    j.field("valid", invalid.empty()).key("reason");
    if (invalid.empty()) {
      j.null();
    } else {
      j.value(invalid);
    }
    j.field("comparable_with_paced_runs", o_.rate != 0);
    j.field("seconds", o_.seconds).field("warmup_seconds", o_.warmup);
    j.field("interval_ns", interval_).field("delay_ns", delay_);
    write_origin(j, gpu_, o_);
    j.field("unit", "ns").field("percentile_method", "nearest rank, ceil(p * n / 100)");
    j.field("first_measured", result_.first_measured);

    const std::vector<TimingSample>& all = result_.samples;
    uint64_t ok = 0, full = 0, missed = 0;
    uint64_t holds[TW_REASON_COUNT] = {};
    for (size_t k = result_.first_measured; k < all.size(); ++k) {
      const TimingSample& s = all[k];
      if (!s.fed) {
        ++full;
      } else if (s.ok) {
        ++ok;
      } else {
        ++holds[s.reason];
      }
      if (s.feed_lateness > kMissedNs) ++missed;
    }
    const auto write_holds = [&j](const uint64_t* counts) {
      j.key("holds").open();
      for (uint32_t r = TW_REASON_FIRST; r < TW_REASON_COUNT; ++r) j.field(reason_name(r), counts[r]);
      j.close();
    };
    j.key("counts").open();
    j.field("pairs", all.size() - result_.first_measured).field("ok", ok).field("full", full);
    j.field("late", holds[TW_REASON_LATE]);
    write_holds(holds);
    j.field("missed_feed_deadlines", missed).field("missed_threshold_ns", kMissedNs).close();
    j.key("whole_run").open();
    j.field("accepted", totals.accepted).field("pairs", totals.pairs).field("ok", totals.delivered);
    j.field("full", totals.full);
    write_holds(totals.holds);
    j.close();

    const TimingCounts c = count_pairs(result_);
    const Summary ready = summarize(result_, &TimingSample::feed_to_ready);
    j.key("summary").open().field("expected_pairs", result_.expected_pairs);
    j.field("delivered", c.delivered).field("late", c.late).field("busy", c.busy);
    j.field("full", c.full).field("missed_feed", c.missed_feed);
    j.field("engine_hold", c.engine_hold).field("no_result", c.no_result);
    j.key("feed_to_ready_ms").open();
    // Every pair the GPU got, late ones included, until it really ended. Busy and full have no time.
    j.field("includes_all_pairs", ready.count == c.delivered + c.late);
    const bool any = ready.count > 0;
    const auto ms = [&](const char* name, double ns) {
      j.field(name, any ? ns / 1e6 : std::nan(""));
    };
    ms("mean", ready.mean);
    ms("p50", static_cast<double>(ready.p50));
    ms("p95", static_cast<double>(ready.p95));
    ms("p99", static_cast<double>(ready.p99));
    ms("max", static_cast<double>(ready.max));
    j.close().close();

    struct Column {
      const char* name;
      int64_t TimingSample::* field;
    };
    static constexpr Column kColumns[] = {
        {"feed_to_ready", &TimingSample::feed_to_ready},
        {"feed_to_gpu_end", &TimingSample::feed_to_gpu_end},
        {"feed_to_copy_begin", &TimingSample::feed_to_copy_begin},
        {"gpu", &TimingSample::gpu},
        {"copy", &TimingSample::copy},
        {"feed_cpu", &TimingSample::feed_cpu},
        {"take_cpu", &TimingSample::take_cpu},
        {"feed_lateness", &TimingSample::feed_lateness},
    };
    j.key("stats").open();
    for (const Column& column : kColumns) {
      const Summary s = summarize(result_, column.field);
      j.key(column.name);
      if (s.count == 0) {
        j.null();
        continue;
      }
      j.open().field("count", s.count).field("mean", s.mean).field("p50", s.p50);
      j.field("p95", s.p95).field("p99", s.p99).field("max", s.max).close();
    }
    j.close();

    j.key("vram");
    monitor_.write_vram(j, session_bytes);
    j.key("gpu_use_percent");
    monitor_.write_gpu_use(j);

    // Every picture, warm-up included. Index = number of the picture; null = not available.
    j.key("samples").open();
    for (const Column& column : kColumns) {
      j.key(column.name).open('[');
      for (const TimingSample& s : all) {
        if (s.*column.field == kNone) {
          j.null();
        } else {
          j.value(s.*column.field);
        }
      }
      j.close(']');
    }
    j.key("result").open('[');
    for (const TimingSample& s : all) {
      j.value(!s.fed ? "full" : s.ok ? "ok" : reason_name(s.reason));
    }
    j.close(']').close().close();
    return j.text() + "\n";
  }

  struct InFlight {
    uint64_t k = 0;
    uint64_t value = 0;
  };

  const TimingOptions& o_;
  TimingResult& result_;
  Gpu gpu_;
  Monitor monitor_;
  Stamper stamper_;
  std::vector<ComPtr<ID3D12Resource>> textures_;
  tw_session* session_ = nullptr;  // left open after an error: the process ends
  ID3D12CommandQueue* queue_ = nullptr;
  uint64_t frequency_ = 0;
  int64_t interval_ = 0;
  int64_t delay_ = 0;
  int64_t origin_ = 0;
  uint64_t pairs_ = 0;
  std::deque<InFlight> in_flight_;
  InFlight last_stamped_;
  std::vector<int64_t> feed_start_;  // QPC ticks, by picture
};

}  // namespace

Summary summarize(const TimingResult& result, int64_t TimingSample::* field) {
  std::vector<int64_t> values;
  for (size_t k = result.first_measured; k < result.samples.size(); ++k) {
    values.push_back(result.samples[k].*field);
  }
  return summarize(std::move(values));
}

TimingCounts count_pairs(const TimingResult& result) {
  TimingCounts out;
  uint64_t seen = 0;
  for (size_t k = result.first_measured; k < result.samples.size(); ++k) {
    const TimingSample& s = result.samples[k];
    ++seen;
    if (!s.fed) {
      ++out.full;
    } else if (s.ok) {
      ++out.delivered;
    } else if (s.reason == TW_REASON_LATE) {
      ++out.late;
    } else if (s.reason == TW_REASON_BUSY) {
      ++out.busy;
    } else if (s.reason == TW_REASON_ENGINE) {
      ++out.engine_hold;
    } else {
      ++out.no_result;
    }
  }
  if (result.expected_pairs > seen) out.missed_feed = result.expected_pairs - seen;
  return out;
}

std::string invalid_reason(const TimingResult& result) {
  size_t warm = 0;
  for (size_t k = 1; k < result.first_measured && k < result.samples.size(); ++k) {
    if (result.samples[k].feed_to_ready != kNone) ++warm;
  }
  if (warm == 0) return "no warm-up: the GPU did no pair before the measured ones";
  const TimingCounts c = count_pairs(result);
  if (c.delivered + c.late + c.busy + c.full + c.engine_hold + c.no_result + c.missed_feed !=
      result.expected_pairs) {
    return "more pairs than expected";
  }
  if (c.missed_feed != 0) return "pairs were never fed";
  if (c.delivered + c.late == 0) return "no pair was generated";
  for (size_t k = result.first_measured; k < result.samples.size(); ++k) {
    const TimingSample& s = result.samples[k];
    const bool worked = s.ok || (s.fed && s.reason == TW_REASON_LATE);
    if (worked != (s.feed_to_ready != kNone)) return "a pair has no time, or one it should not have";
  }
  return {};
}

std::string run_timing(const TimingOptions& options, TimingResult& result) {
  TimingRun run(options, result);
  return run.run();
}

}  // namespace tw::bench
