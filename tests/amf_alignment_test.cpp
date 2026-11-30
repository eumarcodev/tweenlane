// The marked frames test of the AMD FRC engine: which pictures does each tween come from?
// Usage: amf_alignment_test <case> --adapter hardware [--debug-layer] [--trace]
// Only for an AMD GPU, with tests/run_hardware.py: one case per process, under tw-guard --heartbeat. Not
// in ctest, except the case "unsupported", which needs neither and runs on WARP. The judge of the
// pictures is in alignment_judge.h, and has its own test.

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <windows.h>

#include <psapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alignment_judge.h"
#include "alignment_pictures.h"
#include "bench_gpu.h"
#include "check.h"
#include "core/copy.h"
#include "core/session.h"
#include "engines/amf.h"
#include "engines/factory.h"
#include "engines/frc_trace.h"
#include "gate_rescue.h"
#include "gpu_gate.h"
#include "win_process.h"

namespace {

using namespace tw::align;
using tw::AmfOptions;
using tw::FrcStatus;
using tw::bench::Gpu;
using Microsoft::WRL::ComPtr;

constexpr int64_t kInterval = 33'000'000;
constexpr uint32_t kDiscontinuity = TW_PICTURE_DISCONTINUITY;

bool g_debug = false;
bool g_trace = false;
// One component per process, except for the cases that say more: the next one starts in a driver that
// nothing was left in.
int g_components = 1;

void beat() {
  static const HANDLE event = [] {
    wchar_t name[128] = {};
    const DWORD size = GetEnvironmentVariableW(L"TW_GUARD_HEARTBEAT", name, 128);
    return size > 0 && size < 128 ? OpenEventW(EVENT_MODIFY_STATE, FALSE, name) : nullptr;
  }();
  if (event != nullptr) SetEvent(event);
}

// The waits of its uploads and downloads beat. A call into AMF that hangs does not, and the guard sees it.
struct HardwareGpu : Gpu {
  HardwareGpu() : Gpu(false) { beat = ::beat; }
};

const char* name_of(FrcStatus status) {
  switch (status) {
    case FrcStatus::ok: return "ok";
    case FrcStatus::none: return "none";
    case FrcStatus::full: return "full";
    case FrcStatus::eof: return "eof";
    default: return "failed";
  }
}

// One line for each call into FRC.
void print_trace(const tw::FrcTraceEvent& e) {
  const auto text = [](const char* name, const tw::FrcTextureState& s) {
    char line[160];
    std::snprintf(line, sizeof(line), " %s %p fence %p value %llu done %llu state 0x%x", name, s.texture,
                  s.fence, s.value, s.completed, s.state);
    return std::string(line);
  };
  if (e.call == tw::FrcTraceEvent::Call::references) {
    std::printf("trace: surface of %p, %lu references\n", e.texture, e.references);
    return;
  }
  std::string line = text("before", e.before) + text("after", e.after);
  if (e.output.texture != nullptr) line += text("output", e.output);
  std::printf("trace: %s %s %lld us%s flags 0x%x\n",
              e.call == tw::FrcTraceEvent::Call::submit ? "submit" : "query", name_of(e.status), e.ns / 1000,
              line.c_str(), static_cast<unsigned>(e.output_flags));
}

// Whatever happens, the process ends.
DWORD WINAPI watchdog(void*) {
  Sleep(100000);
  std::fputs("the test took too long\n", stderr);
  TerminateProcess(GetCurrentProcess(), 9);
  return 0;
}

double now_ms() { return static_cast<double>(tw::bench::qpc_ns(tw::bench::qpc())) / 1e6; }

void must(HRESULT hr, const char* what) { tw::bench::must(hr, what, nullptr); }

// ---- pictures

constexpr int kFlats = 24;
int flat_level(uint64_t n) { return 40 + 8 * static_cast<int>(n % kFlats); }
int flat_u(uint64_t n) { return 60 + 4 * static_cast<int>(n % kFlats); }
int flat_v(uint64_t n) { return 200 - 4 * static_cast<int>(n % kFlats); }

Bytes flat(const Shape& s, uint64_t n) {
  Bytes out(s.bytes(), static_cast<uint8_t>(flat_level(n)));
  if (s.nv12()) {
    for (size_t i = static_cast<size_t>(s.width) * s.height; i < out.size(); i += 2) {
      out[i] = static_cast<uint8_t>(flat_u(n));
      out[i + 1] = static_cast<uint8_t>(flat_v(n));
    }
  }
  return out;
}

// ---- engines around the engine

class Wrapper : public tw::ExternalEngine {
 public:
  explicit Wrapper(std::unique_ptr<tw::Engine> inner) : inner_(std::move(inner)) {}
  bool process(const tw::ExternalPair& pair, tw::ExternalResult& result) override {
    return inner_->external()->process(pair, result) && change(pair, result);
  }
  uint64_t vram_bytes() const override { return inner_->vram_bytes(); }
  virtual bool change(const tw::ExternalPair&, tw::ExternalResult&) { return true; }

 private:
  std::unique_ptr<tw::Engine> inner_;
};

// Counts the pairs with GPU work, those that were held included: the session signals a value for each.
class Counter : public Wrapper {
 public:
  Counter(std::unique_ptr<tw::Engine> inner, std::shared_ptr<uint64_t> count)
      : Wrapper(std::move(inner)), count_(std::move(count)) {}
  bool change(const tw::ExternalPair&, tw::ExternalResult& result) override {
    *count_ += result.submitted ? 1 : 0;
    return true;
  }

 private:
  std::shared_ptr<uint64_t> count_;
};

// These two are wrong on purpose. A hold stays one.
class ReturnsA : public Wrapper {
 public:
  using Wrapper::Wrapper;
  bool change(const tw::ExternalPair& pair, tw::ExternalResult& result) override {
    if (result.texture == nullptr) return true;
    result.texture = pair.a;
    result.texture_state = D3D12_RESOURCE_STATE_COMMON;
    return true;
  }
};

// The result of the pair before (of this one, the first time).
class ReturnsPrevious : public Wrapper {
 public:
  ReturnsPrevious(std::unique_ptr<tw::Engine> inner, Gpu& gpu, const Shape& s)
      : Wrapper(std::move(inner)) {
    D3D12_COMMAND_QUEUE_DESC desc = {};
    desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    must(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue_)), "CreateCommandQueue");
    must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence");
    for (int i = 0; i < 2; ++i) {
      kept_[i] = gpu.make_texture(s.width, s.height, s.format);
      must(gpu.device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocators_[i])),
           "CreateCommandAllocator");
      must(gpu.device->CreateCommandList(0, desc.Type, allocators_[i].Get(), nullptr,
                                         IID_PPV_ARGS(&lists_[i])),
           "CreateCommandList");
      must(lists_[i]->Close(), "Close");
    }
  }
  bool change(const tw::ExternalPair&, tw::ExternalResult& result) override {
    if (result.texture == nullptr) return true;
    const int i = static_cast<int>(value_ % 2);
    ID3D12GraphicsCommandList* list = lists_[i].Get();
    // The GPU is done with the pair before, the one that used these.
    must(allocators_[i]->Reset(), "Reset");
    must(list->Reset(allocators_[i].Get(), nullptr), "Reset");
    const auto barrier = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES from,
                             D3D12_RESOURCE_STATES to) {
      if (from == to) return;
      D3D12_RESOURCE_BARRIER b = {};
      b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
      list->ResourceBarrier(1, &b);
    };
    barrier(result.texture, result.texture_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barrier(kept_[i].Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    tw::record_copy(list, kept_[i].Get(), result.texture);
    barrier(kept_[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    barrier(result.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, result.texture_state);
    must(list->Close(), "Close");
    tw::ExternalResult::Wait& ready = result.waits[1];  // of the output, see frc.cpp
    must(queue_->Wait(ready.fence, ready.value), "Wait");
    ID3D12CommandList* lists[] = {list};
    queue_->ExecuteCommandLists(1, lists);
    must(queue_->Signal(fence_.Get(), ++value_), "Signal");
    ready = {fence_.Get(), value_};
    result.texture = kept_[value_ == 1 ? i : 1 - i].Get();
    result.texture_state = D3D12_RESOURCE_STATE_COMMON;
    return true;
  }

 private:
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fence_;
  ComPtr<ID3D12Resource> kept_[2];
  ComPtr<ID3D12CommandAllocator> allocators_[2];
  ComPtr<ID3D12GraphicsCommandList> lists_[2];
  uint64_t value_ = 0;
};

enum class Wrong { none, a, previous };

// ---- the host

class Client {
 public:
  Client(Gpu& gpu, const Shape& shape, const AmfOptions& options = {}, Wrong wrong = Wrong::none,
         int64_t interval = kInterval)
      : gpu_(gpu), shape_(shape), interval_(interval) {
    if (--g_components < 0) throw std::runtime_error("more components than the case may have");
    tw_setup setup = {};
    setup.size = sizeof(setup);
    setup.width = shape.width;
    setup.height = shape.height;
    setup.format = shape.format;
    setup.color = TW_COLOR_SDR_BT709;
    setup.engine = TW_ENGINE_AMF;
    setup.device = gpu.device.Get();
    setup.interval_ns = interval;
    setup.delay_ns = 1'000'000'000;
    std::unique_ptr<tw::Engine> engine;
    AmfOptions with = options;
    if (g_trace) with.trace = print_trace;
    beat();  // between the steps, not from another thread: see HardwareGpu
    tw::bench::must(tw::make_engine(setup, engine, with), "make_engine", setup.device);
    beat();
    if (wrong == Wrong::a) engine = std::make_unique<ReturnsA>(std::move(engine));
    if (wrong == Wrong::previous) {
      engine = std::make_unique<ReturnsPrevious>(std::move(engine), gpu, shape);
    }
    engine = std::make_unique<Counter>(std::move(engine), submitted_);
    tw::bench::must(tw::open_session(&setup, std::move(engine), &session_), "open_session",
                    setup.device);
    beat();
    for (ComPtr<ID3D12Resource>& t : textures_) {
      t = gpu.make_texture(shape.width, shape.height, shape.format);
    }
    beat();
  }
  ~Client() {
    if (session_ == nullptr) return;
    beat();
    TW_CHECK(tw_close(session_) == TW_OK);
    beat();
  }
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  // `after`: the session sees the picture as ready only then. tw_feed must not wait for it: if it does, the
  // gate opens after 2 s and the test ends as a failure.
  void feed(const Bytes& bytes, uint32_t flags = 0, ID3D12Fence* after = nullptr,
            uint64_t value = 0) {
    beat();
    ID3D12Resource* texture = textures_[fed_++ % 2].Get();
    gpu_.upload(texture, bytes.data());
    feed_texture(texture, flags, after, value);
  }
  void feed_texture(ID3D12Resource* texture, uint32_t flags, ID3D12Fence* after, uint64_t value) {
    tw_picture p = {};
    p.size = sizeof(p);
    p.flags = flags;
    p.texture = texture;
    p.ready_fence = after != nullptr ? after : gpu_.fence.Get();
    p.ready_value = after != nullptr ? value : gpu_.fence_value;
    if ((flags & TW_PICTURE_REPEAT) == 0) time_ += interval_;
    p.time_ns = time_;
    p.id = id_++;
    tw_release r = {};
    r.size = sizeof(r);
    const uint64_t before = *submitted_;
    std::optional<tw::GateRescue> rescue;
    if (after != nullptr) rescue.emplace(after, value, 2000);
    fed_at_ms = now_ms();
    const tw_status status = tw_feed(session_, &p, &r);
    feed_ms = now_ms() - fed_at_ms;
    if (rescue && rescue->fired()) {
      throw std::runtime_error("tw_feed waited on the CPU for a picture that was not ready");
    }
    tw::bench::must(status, "tw_feed", gpu_.device.Get());
    if (r.fence == nullptr) return;  // a repeat
    release_fence = r.fence;
    release_value = r.value;
    done_value_ = r.value + (*submitted_ - before);
  }
  void skip_time() { time_ += 5 * interval_; }  // the next picture comes after a gap
  void drain() {
    tw::bench::wait_fence(gpu_.device.Get(), release_fence, done_value_, beat);
  }
  // Takes the next result. False: a hold, see `reason`.
  bool take(Bytes& out, bool read = true) {
    tw_tween t = {};
    t.size = sizeof(t);
    const tw_status status = tw_take(session_, 0, &t);
    reason = t.reason;
    if (status == TW_HOLD) return false;
    tw::bench::must(status, "tw_take", gpu_.device.Get());
    TW_CHECK(t.gpu_ns == 0);
    out.resize(read ? shape_.bytes() : 0);
    if (read) gpu_.download(t.texture, out.data());
    TW_CHECK(tw_give_back(session_, &t, nullptr, 0) == TW_OK);
    return true;
  }
  // Feeds a picture that must give a tween, and waits for it.
  Bytes tween(const Bytes& bytes) {
    feed(bytes);
    drain();
    Bytes out;
    if (!take(out)) {
      TW_CHECK(!"a hold instead of a tween");
      std::fprintf(stderr, "reason %u\n", reason);
      out.assign(shape_.bytes(), 0);
    }
    return out;
  }
  void hold(const Bytes& bytes, tw_reason expected, uint32_t flags = 0) {
    feed(bytes, flags);
    drain();
    Bytes out;
    TW_CHECK(!take(out) && reason == static_cast<uint32_t>(expected));
  }
  // The first three pictures. None gives a tween (see the table in frc.cpp): one is needed for a
  // pair, and the component begins with one output that is not trusted and one that is a copy.
  template <typename F>  // picture(n), n from 0
  void begin(F&& picture) {
    hold(picture(uint64_t{0}), TW_REASON_FIRST);
    hold(picture(uint64_t{1}), TW_REASON_ENGINE);
    hold(picture(uint64_t{2}), TW_REASON_ENGINE);
  }
  tw_status close() {
    beat();
    return tw_close(std::exchange(session_, nullptr));
  }
  uint64_t engine_bytes() const { return tw::engine_bytes(session_); }

  uint32_t reason = 0;
  double feed_ms = 0;  // how long the last tw_feed took
  double fed_at_ms = 0;  // when it was called
  ID3D12Fence* release_fence = nullptr;
  uint64_t release_value = 0;

 private:
  Gpu& gpu_;
  const Shape shape_;
  const int64_t interval_;
  std::shared_ptr<uint64_t> submitted_ = std::make_shared<uint64_t>(0);
  tw_session* session_ = nullptr;
  ComPtr<ID3D12Resource> textures_[2];
  uint64_t fed_ = 0;
  uint64_t id_ = 0;
  uint64_t done_value_ = 0;
  int64_t time_ = 0;
};

const char* name_of(const Shape& s) { return s.nv12() ? "nv12" : "rgba8"; }

struct Combination {
  Shape shape;
  AmfOptions options;
  std::string name;
};
std::vector<Combination> combinations() {
  std::vector<Combination> out;
  for (const uint32_t format : {TW_FORMAT_RGBA8, TW_FORMAT_NV12}) {
    for (const bool high : {false, true}) {
      for (const bool fallback : {true, false}) {
        Combination c;
        c.shape.format = format;
        c.options.high = high;
        c.options.fallback = fallback;
        c.name = std::string(name_of(c.shape)) + (high ? "_high" : "_super") + (fallback ? "_on" : "_off");
        out.push_back(c);
      }
    }
  }
  return out;
}
Combination combination(std::string_view name) {
  for (Combination& c : combinations()) {
    if (c.name == name) return c;
  }
  throw std::runtime_error("no such combination");
}

// ---- before anything else: one session, one tween

// Nothing of the debug layer may be ignored here: with --debug-layer, its errors fail the case.
void check_messages(Gpu& gpu) {
  ComPtr<ID3D12InfoQueue> messages;
  if (FAILED(gpu.device.As(&messages))) {
    std::puts("no debug layer");
    TW_CHECK(!g_debug);
    return;
  }
  for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    messages->GetMessage(i, nullptr, &size);
    std::vector<uint64_t> storage(size / sizeof(uint64_t) + 1);
    auto* m = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
    if (FAILED(messages->GetMessage(i, m, &size)) || m->Severity > D3D12_MESSAGE_SEVERITY_WARNING) continue;
    std::fprintf(stderr, "debug layer: %s\n", m->pDescription);
    TW_CHECK(m->Severity == D3D12_MESSAGE_SEVERITY_WARNING);
  }
}

void test_smoke() {
  HardwareGpu gpu;
  const Shape s;
  {
    Client c(gpu, s);
    c.begin([&](uint64_t n) { return scene(s, 1, n); });
    const Bytes out = c.tween(scene(s, 1, 3));
    const int e = scene_extreme(s.luma(out), 1);
    std::printf("smoke: one tween, extreme %d, tw_feed %.2f ms\n", e, c.feed_ms);
    TW_CHECK(scene_clean(e, 1));
    TW_CHECK(c.close() == TW_OK);
  }
  beat();
  TW_CHECK(SUCCEEDED(gpu.device->GetDeviceRemovedReason()));
  check_messages(gpu);
}

// ---- a) flat frames

struct FlatCounts : Counts {
  int late[4] = {};  // of the interval [n-k, n-k+1], k pairs late: for the log
  int uneven = 0, chroma = 0, alpha = 0;
};

// The content decides, never a timestamp.
void classify_flat(const Shape& s, const Bytes& out, uint64_t n, FlatCounts& c) {
  const size_t luma_bytes = s.nv12() ? static_cast<size_t>(s.width) * s.height : out.size();
  const int v = out[0];
  int low = 255, high = 0;
  bool alpha = true;
  for (size_t i = 0; i < luma_bytes; ++i) {
    if (!s.nv12() && i % 4 == 3) {  // the alpha of these pictures is the level as well
      alpha = alpha && abs(out[i] - v) <= 1;
      continue;
    }
    low = std::min<int>(low, out[i]);
    high = std::max<int>(high, out[i]);
  }
  if (high - low > 1) ++c.uneven;
  if (!alpha) ++c.alpha;
  Kind kind = judge_flat(low, high, flat_level(n), flat_level(n + 1));
  if (s.nv12()) {
    bool middle = true;
    for (size_t i = luma_bytes; i < out.size(); i += 2) {
      const int u = out[i], w = out[i + 1];
      if (u < flat_u(n) || u > flat_u(n + 1) || w > flat_v(n) || w < flat_v(n + 1)) {
        kind = Kind::outside;
      }
      middle = middle && abs(2 * u - flat_u(n) - flat_u(n + 1)) <= 4 &&
               abs(2 * w - flat_v(n) - flat_v(n + 1)) <= 4;
    }
    if (!middle) ++c.chroma;
  }
  c.add(kind);
  for (uint64_t k = 0; k < 4 && k <= n; ++k) {
    const int from = flat_level(n - k), to = flat_level(n - k + 1);
    if (from < to && v > from && v < to) ++c.late[k];
  }
}

FlatCounts run_flat(Gpu& gpu, const Shape& s, const AmfOptions& o, Wrong wrong, int outputs) {
  FlatCounts c;
  std::vector<Bytes> flats;
  for (uint64_t n = 0; n < kFlats; ++n) flats.push_back(flat(s, n));
  Client client(gpu, s, o, wrong);
  client.begin([&](uint64_t n) { return flats[n]; });
  for (uint64_t n = 2; c.outputs < outputs; ++n) {
    const Bytes out = client.tween(flats[(n + 1) % kFlats]);
    if (tw_check_detail::failures > 20) break;
    if ((n + 1) % kFlats == 0) continue;  // from 224 back to 40: not between two neighbors
    classify_flat(s, out, n, c);
  }
  return c;
}

void print(const std::string& name, const FlatCounts& c) {
  std::printf("%s: %d outputs; exactly A %d, exactly B %d, blend %d, else between %d, outside %d; "
              "0 pairs late %d, 1 late %d, 2 late %d, 3 late %d; uneven %d, chroma off %d, alpha off %d\n",
              name.c_str(), c.outputs, c.equal_a, c.equal_b, c.blend, c.between, c.outside, c.late[0],
              c.late[1], c.late[2], c.late[3], c.uneven, c.chroma, c.alpha);
}

// The criterion of the plan, strictly between A and B, is the default. With the fallback off what
// equals A, B or a blend is reported, and only content from outside the pair fails.
bool flat_aligned(const FlatCounts& c, bool strict = true) {
  return flat_passes(c, strict) && (!strict || (c.uneven == 0 && c.chroma == 0));
}

// A wrong type of memory ends the session (see usable() in amf.cpp), so every tween of these has the
// right one.
void test_flat(const char* name) {
  HardwareGpu gpu;
  const Combination k = combination(name);
  const FlatCounts c = run_flat(gpu, k.shape, k.options, Wrong::none, 130);
  print(k.name, c);
  TW_CHECK(flat_aligned(c, k.options.fallback));
}

void test_flat_1000() {
  HardwareGpu gpu;
  const Shape s;
  const FlatCounts c = run_flat(gpu, s, {}, Wrong::none, 1000);
  print("rgba8 SUPER fallback on", c);
  TW_CHECK(flat_aligned(c) && c.outputs == 1000);
}

void test_flat_wrong() {
  HardwareGpu gpu;
  for (const uint32_t format : {TW_FORMAT_RGBA8, TW_FORMAT_NV12}) {
    Shape s;
    s.format = format;
    const FlatCounts a = run_flat(gpu, s, {}, Wrong::a, 60);
    print("engine that returns A", a);
    TW_CHECK(!flat_aligned(a) && a.equal_a == a.outputs);
    const FlatCounts p = run_flat(gpu, s, {}, Wrong::previous, 60);
    print("engine that returns the previous result", p);
    TW_CHECK(!flat_aligned(p) && !flat_aligned(p, false) && p.late[1] >= p.outputs - 5);
  }
}

// ---- b) motion

struct MotionCounts : Counts {
  int marker_half = 0, marker_off = 0;
  double worst_error = 0, worst_off = 0;  // `off`: pixels from the middle, in any axis
  SurveyStats survey;
};
MotionCounts run_motion(Gpu& gpu, const Shape& s, const AmfOptions& o, Wrong wrong, int dx, int dy,
                        int outputs, Content content = Content::noise8) {
  MotionCounts c;
  Client client(gpu, s, o, wrong);
  client.begin([&](uint64_t n) { return moving(s, n, dx, dy, content); });
  Plane a = s.luma(moving(s, 2, dx, dy, content));
  for (uint64_t n = 2; n < 2 + static_cast<uint64_t>(outputs); ++n) {
    const Bytes next = moving(s, n + 1, dx, dy, content);
    const Plane b = s.luma(next), out = s.luma(client.tween(next));
    beat();
    const Motion m = judge_motion(a, b, out, motion_region(s), dx, dy);
    beat();
    c.add(m.kind);
    c.worst_error = std::max({c.worst_error, m.from_a.error, m.from_b.error});
    c.worst_off = std::max({c.worst_off, std::abs(m.from_a.x - dx / 2.0), std::abs(m.from_a.y - dy / 2.0),
                            std::abs(m.from_b.x + dx / 2.0), std::abs(m.from_b.y + dy / 2.0)});
    if (m.kind != Kind::half && c.outputs - c.half <= 2) {
      std::printf("  n %llu: (%.2f,%.2f) from A, (%.2f,%.2f) from B, mean error %.1f and %.1f\n", n,
                  m.from_a.x, m.from_a.y, m.from_b.x, m.from_b.y, m.from_a.error, m.from_b.error);
    }
    // A cross-fade has a marker of the wrong width, so it does not pass for one in the middle.
    const Bar bar = find_bar(out, 20 + kMarker / 2, 147.5);
    const double middle = (marker_x(n) + marker_x(n + 1) + static_cast<int>(kMarker)) / 2.0;
    c.survey.add(m, dx, dy, bar_half(bar, middle, kMarker));
    if (bar_half(bar, middle, kMarker)) {
      ++c.marker_half;
    } else if (++c.marker_off <= 2) {
      std::printf("  n %llu: the middle of the marker at %.2f, %.2f wide; expected %.2f\n", n, bar.middle,
                  bar.width, middle);
    }
    a = b;
  }
  return c;
}

void print(const std::string& name, int dx, int dy, const MotionCounts& c) {
  std::printf("%s (%d,%d): %d outputs; half way %d, else between %d, exactly A %d, exactly B %d, blend %d, "
              "outside %d; at most %.2f pixels off, mean error %.2f; marker half way %d, not %d\n",
              name.c_str(), dx, dy, c.outputs, c.half, c.between, c.equal_a, c.equal_b, c.blend, c.outside,
              c.worst_off, c.worst_error, c.marker_half, c.marker_off);
}

void test_motion(const char* name) {
  HardwareGpu gpu;
  const Combination k = combination(name);
  const MotionCounts c = run_motion(gpu, k.shape, k.options, Wrong::none, 8, 0, 20);
  print(k.name, 8, 0, c);
  TW_CHECK(motion_passes(c, k.options.fallback));
}

// Half of an odd displacement as well, within half a pixel.
void test_motion_speed(int dx, int dy) {
  HardwareGpu gpu;
  const MotionCounts c = run_motion(gpu, {}, {}, Wrong::none, dx, dy, 8);
  print("rgba8 SUPER fallback on", dx, dy, c);
  TW_CHECK(motion_passes(c, true));
}

std::string_view g_case;

// INFORMATION ONLY: where FRC puts each kind of content, whatever the place is. See alignment_survey_test.cpp
// for how far the numbers can be trusted. Only the machine can fail it: the device, the session, or an output
// that is missing. The name of the case says what it is.
void test_survey() {
  constexpr int kOutputs = 8;
  const std::optional<Survey> k = parse_survey(g_case.substr(std::string_view("survey_").size()));
  if (!k) throw std::runtime_error("no such survey");
  std::printf("%s: INFORMATION ONLY, the quality decides nothing. The wanted place is (%.1f,%.1f) from A\n",
              g_case.data(), k->dx / 2.0, k->dy / 2.0);
  HardwareGpu gpu;
  Shape s;
  if (k->hd) s = {TW_FORMAT_RGBA8, 1920, 1080};
  AmfOptions options;
  options.high = k->high;
  const MotionCounts c = run_motion(gpu, s, options, Wrong::none, k->dx, k->dy, kOutputs, k->content);
  print(std::string(g_case), k->dx, k->dy, c);
  const Shift a = c.survey.from_a(), b = c.survey.from_b();
  std::printf("%s: mean shift (%.2f,%.2f) from A, (%.2f,%.2f) from B; mean error %.2f and %.2f, worst %.2f; "
              "half way by place %d of %d; marker half way %d (it moves by %d)\n",
              g_case.data(), a.x, a.y, b.x, b.y, a.error, b.error, c.survey.worst_error, c.survey.half,
              c.survey.outputs, c.survey.marker_half, kMarkerStep);
  if (tw_check_detail::failures > 0) std::printf("%s: NOT VALID, an output is missing\n", g_case.data());
  TW_CHECK(c.survey.outputs == kOutputs);
  TW_CHECK(SUCCEEDED(gpu.device->GetDeviceRemovedReason()));
}

void test_motion_wrong() {
  HardwareGpu gpu;
  const Shape s;
  const MotionCounts a = run_motion(gpu, s, {}, Wrong::a, 8, 0, 12);
  print("engine that returns A", 8, 0, a);
  TW_CHECK(a.half == 0 && a.equal_a == a.outputs && a.marker_half == 0);
  const MotionCounts p = run_motion(gpu, s, {}, Wrong::previous, 8, 0, 12);
  print("engine that returns the previous result", 8, 0, p);
  TW_CHECK(p.half <= 1 && p.marker_half <= 1 && !motion_passes(p, false));
}

// ---- c) history

// After a run of one scene comes the other one, in every way that breaks the contiguity. `gated`: the
// pictures become ready only after everything was submitted.
void test_history_case(const Shape& s, int from, int to, const char* how, bool gated) {
  HardwareGpu gpu;
  ComPtr<ID3D12Fence> gate;
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "CreateFence");
  const std::string_view kind = how;
  Client c(gpu, s);
  Bytes out;
  c.begin([&](uint64_t n) { return scene(s, from, n); });
  for (uint64_t n = 3; n <= 8; ++n) c.tween(scene(s, from, n));
  if (kind == "busy") {
    // The scene changes without notice in the picture that is skipped: the worst case.
    c.feed(scene(s, from, 9), 0, gate.Get(), 1);
    c.feed(scene(s, to, 20));
    must(gate->Signal(1), "Signal");
    c.drain();
    TW_CHECK(c.take(out) && !c.take(out) && c.reason == TW_REASON_BUSY);
  } else if (kind == "gap") {
    c.skip_time();
    c.hold(scene(s, to, 20), TW_REASON_GAP);
  } else {
    c.hold(scene(s, to, 20), TW_REASON_DISCONTINUITY, kDiscontinuity);
  }
  std::string text;
  int bad = 0;
  double first_ms = 0, worst_ms = 0;
  for (uint64_t n = 21; n <= 25; ++n) {
    c.feed(scene(s, to, n), 0, gated ? gate.Get() : nullptr, n);
    if (gated) must(gate->Signal(n), "Signal");
    c.drain();
    if (n == 21) first_ms = c.feed_ms;
    worst_ms = std::max(worst_ms, c.feed_ms);
    if (!c.take(out)) {
      // The pair after the cut may be a hold of the engine. No other one.
      TW_CHECK(n == 21 && c.reason == TW_REASON_ENGINE);
      text += " hold";
      continue;
    }
    const Plane picture = s.luma(out);
    const int e = scene_extreme(picture, to);
    if (!scene_clean(e, to)) ++bad;
    text += " " + std::to_string(e);
    // This pair, half way: scene 1 moves by -8 and scene 2 by 8.
    const int speed = to == 1 ? -8 : 8;
    if (s.width > 640) continue;  // the search is for small pictures
    const Plane a = s.luma(scene(s, to, n - 1)), b = s.luma(scene(s, to, n));
    const Motion m = judge_motion(a, b, picture, motion_region(s), speed, 0);
    if (m.kind != Kind::half) {
      text += " (shift " + std::to_string(m.from_a.x) + ", " + std::to_string(m.from_b.x) + ")";
      ++bad;
    }
  }
  std::printf("%s %ux%u, scene %d then %d, %s%s: extremes%s; tw_feed %.2f ms, then at most %.2f\n",
              name_of(s), s.width, s.height, from, to, how, gated ? ", gated" : "", text.c_str(),
              first_ms, worst_ms);
  TW_CHECK(bad == 0);
}

// A repeat is not a picture: A is still the end of the history, and nothing is submitted again.
// Two components, but never both with work: each one is drained before the other is fed.
void test_repeat(uint32_t format) {
  HardwareGpu gpu;
  Shape s;
  s.format = format;
  Client c(gpu, s);
  Client d(gpu, s);
  c.begin([&](uint64_t n) { return scene(s, 2, 16 + n); });
  d.begin([&](uint64_t n) { return scene(s, 2, 16 + n); });
  for (uint64_t n = 19; n < 24; ++n) {
    const Bytes picture = scene(s, 2, n);
    TW_CHECK(c.tween(picture) == d.tween(picture));
    c.feed(scene(s, 1, n), TW_PICTURE_REPEAT);  // another content, and ignored
  }
}

// ---- d) synchronization and life of the objects

std::vector<Bytes> reference(Gpu& gpu, const Shape& s, int which, int pairs) {
  Client c(gpu, s);
  std::vector<Bytes> out;
  c.begin([&](uint64_t n) { return scene(s, which, n); });
  for (int n = 3; n <= pairs; ++n) out.push_back(c.tween(scene(s, which, static_cast<uint64_t>(n))));
  return out;
}

// The input is written again as soon as the release fence allows it, queued on the GPU beforehand. The
// run without the overwrite has the same gates. Every byte of both must be the same.
std::vector<Bytes> overwrite_run(Gpu& gpu, const Shape& s, int pairs, bool overwrite,
                                 double* vram_mib) {
  D3D12_COMMAND_QUEUE_DESC desc = {};
  desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> gate, done;
  must(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
  must(gpu.device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)), "allocator");
  must(gpu.device->CreateCommandList(0, desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
       "CreateCommandList");
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "CreateFence");
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "CreateFence");
  ComPtr<ID3D12Resource> input = gpu.make_texture(s.width, s.height, s.format);
  ComPtr<ID3D12Resource> garbage = gpu.make_texture(s.width, s.height, s.format);
  gpu.upload(garbage.Get(), scene(s, 1, 99).data());
  D3D12_RESOURCE_BARRIER b[2] = {};
  b[0].Transition = {input.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                     D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
  b[1].Transition = {garbage.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                     D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
  list->ResourceBarrier(2, b);
  tw::record_copy(list.Get(), input.Get(), garbage.Get());
  for (D3D12_RESOURCE_BARRIER& x : b) std::swap(x.Transition.StateBefore, x.Transition.StateAfter);
  list->ResourceBarrier(2, b);
  must(list->Close(), "Close");

  Client c(gpu, s);
  std::vector<Bytes> outputs;
  for (int n = 0; n <= pairs; ++n) {
    const uint64_t value = static_cast<uint64_t>(n) + 1;
    gpu.upload(input.Get(), scene(s, 2, static_cast<uint64_t>(n)).data());
    c.feed_texture(input.Get(), 0, gate.Get(), value);
    must(queue->Wait(c.release_fence, c.release_value), "Wait");
    ID3D12CommandList* lists[] = {list.Get()};
    if (overwrite) queue->ExecuteCommandLists(1, lists);
    must(queue->Signal(done.Get(), value), "Signal");
    must(gate->Signal(value), "Signal");
    tw::bench::wait_fence(gpu.device.Get(), done.Get(), value, beat);
    c.drain();
    Bytes out;
    const bool ok = c.take(out);
    TW_CHECK(ok == (n > 2));  // see begin()
    if (ok) outputs.push_back(std::move(out));
    beat();
  }
  if (vram_mib != nullptr) *vram_mib = static_cast<double>(c.engine_bytes()) / 1048576.0;
  return outputs;
}

void test_overwrite(const Shape& s, int pairs) {
  HardwareGpu gpu;
  double vram = 0;
  const std::vector<Bytes> clean = overwrite_run(gpu, s, pairs, false, nullptr);
  const std::vector<Bytes> dirty = overwrite_run(gpu, s, pairs, true, &vram);
  int same = 0;
  TW_CHECK(clean.size() == dirty.size() && static_cast<int>(clean.size()) == pairs - 2);
  for (size_t i = 0; i < clean.size() && i < dirty.size(); ++i) same += clean[i] == dirty[i] ? 1 : 0;
  std::printf("%s %ux%u: %d of %d outputs equal, byte by byte, with and without the overwrite; the "
              "engine allocated %.1f MiB (measured)\n",
              name_of(s), s.width, s.height, same, pairs - 2, vram);
  TW_CHECK(same == pairs - 2);
}

void test_two_sessions() {
  HardwareGpu gpu;
  Shape s, t;
  t.format = TW_FORMAT_NV12;
  t.width = 480;
  t.height = 270;
  const std::vector<Bytes> first = reference(gpu, s, 1, 12);
  const std::vector<Bytes> second = reference(gpu, t, 2, 12);
  Client a(gpu, s);
  Client b(gpu, t);
  a.begin([&](uint64_t n) { return scene(s, 1, n); });
  b.begin([&](uint64_t n) { return scene(t, 2, n); });
  int same = 0;
  for (uint64_t n = 3; n <= 12; ++n) {
    a.feed(scene(s, 1, n));
    b.feed(scene(t, 2, n));  // both are in flight
    a.drain();
    b.drain();
    Bytes out;
    if (a.take(out) && out == first[n - 3]) ++same;
    if (b.take(out) && out == second[n - 3]) ++same;
  }
  std::printf("two sessions: %d of 20 outputs equal to those of each one alone\n", same);
  TW_CHECK(same == 20);
}

void test_open_close() {
  HardwareGpu gpu;
  const Shape s;
  const Bytes pictures[] = {scene(s, 1, 0), scene(s, 1, 1), scene(s, 1, 2), scene(s, 1, 3), scene(s, 1, 4)};
  const auto memory = [&](int i) {
    PROCESS_MEMORY_COUNTERS_EX p = {};
    p.cb = sizeof(p);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&p),
                         sizeof(p));
    const double vram = static_cast<double>(gpu.memory().CurrentUsage) / 1048576.0;
    const double committed = static_cast<double>(p.PrivateUsage) / 1048576.0;
    std::printf("after %d sessions: VRAM %.1f MiB, committed %.1f MiB\n", i, vram, committed);
    return std::pair(vram, committed);
  };
  memory(0);
  std::pair<double, double> early;
  for (int i = 1; i <= 100; ++i) {
    {
      Client c(gpu, s);
      c.begin([&](uint64_t n) { return pictures[n]; });
      c.tween(pictures[3]);
      if (i % 2 == 0) {
        c.feed(pictures[4]);  // closed with the pair in flight
      } else {
        c.tween(pictures[4]);
      }
    }
    if (i == 20) early = memory(i);
    if (i == 50) memory(i);
  }
  const std::pair<double, double> late = memory(100);
  TW_CHECK(late.first - early.first < 8 && late.second - early.second < 40);
}

void test_close() {
  HardwareGpu gpu;
  const Shape s;
  ComPtr<ID3D12Fence> gate;
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "CreateFence");
  for (uint64_t i = 1; i <= 3; ++i) {
    Client c(gpu, s);
    // With the first pair of the component in flight, with the third, and with the fourth.
    if (i == 1) c.hold(scene(s, 1, 0), TW_REASON_FIRST);
    if (i > 1) c.begin([&](uint64_t n) { return scene(s, 1, n); });
    if (i > 2) c.tween(scene(s, 1, 3));
    c.feed(scene(s, 1, i > 2 ? 4 : 3), 0, gate.Get(), i);
    must(gate->Signal(i), "Signal");
    TW_CHECK(c.close() == TW_OK);
  }
  // The host never makes its picture ready: after 2 s everything is leaked, and nothing breaks when
  // the work runs after all.
  Client c(gpu, s);
  c.begin([&](uint64_t n) { return scene(s, 1, n); });
  c.tween(scene(s, 1, 3));
  c.feed(scene(s, 1, 4), 0, gate.Get(), 100);
  const double start = now_ms();
  TW_CHECK(c.close() == TW_TIMEOUT);
  std::printf("close with a picture that is never ready: %.0f ms\n", now_ms() - start);
  must(gate->Signal(100), "Signal");
  Sleep(200);
  beat();
  TW_CHECK(SUCCEEDED(gpu.device->GetDeviceRemovedReason()));
}

// RemoveDevice is of this device only: the driver is not reset.
void test_lost() {
  HardwareGpu gpu;
  const Shape s;
  Client c(gpu, s);
  c.begin([&](uint64_t n) { return scene(s, 1, n); });
  c.tween(scene(s, 1, 3));
  ComPtr<ID3D12Device5> device5;
  must(gpu.device.As(&device5), "ID3D12Device5");
  device5->RemoveDevice();
  TW_CHECK(c.close() == TW_OK);
}

// What the CPU of the calls costs, by kind of pair. Not a benchmark: no pace.
void test_feed_cpu(uint32_t format) {
  HardwareGpu gpu;
  Shape s;
  s.format = format;
  s.width = 3840;
  s.height = 2160;
  const Bytes pictures[] = {scene(s, 1, 0), scene(s, 1, 1)};
  Client c(gpu, s);
  c.begin([&](uint64_t n) { return pictures[n % 2]; });
  std::string text;
  for (int i = 3; i <= 10; ++i) {
    c.tween(pictures[i % 2]);
    text += " " + std::to_string(c.feed_ms);
  }
  std::printf("%s 4K, tw_feed from the fourth picture on, ms:%s\n", name_of(s), text.c_str());
  for (int i = 0; i < 2; ++i) {
    c.hold(pictures[0], TW_REASON_DISCONTINUITY, kDiscontinuity);
    c.hold(pictures[1], TW_REASON_ENGINE);
    const double cut = c.feed_ms;
    c.tween(pictures[0]);
    std::printf("%s 4K, tw_feed of the first pair after a cut: %.2f ms, of the next one %.2f ms\n",
                name_of(s), cut, c.feed_ms);
  }
}

// At the real pace, with a cut every two seconds. 30 pairs per second decide (see judge_pace); 60 are
// information only. The textures are ready beforehand, so that nothing else works between pictures.
// With `pending` the session sees each one as ready only 2 ms after tw_feed returned, except for the first
// ten: then the component is warm, and the first pending picture does not pay for its start.
void test_pace(uint32_t format, int rate, bool decides, bool pending = false) {
  HardwareGpu gpu;
  Shape s;
  s.format = format;
  s.width = 3840;
  s.height = 2160;
  constexpr uint64_t kPictures = 4;
  ComPtr<ID3D12Resource> textures[2][kPictures];
  for (int which = 0; which < 2; ++which) {
    for (uint64_t n = 0; n < kPictures; ++n) {
      textures[which][n] = gpu.make_texture(s.width, s.height, s.format);
      const Bytes picture = scene(s, which + 1, n);
      beat();
      gpu.upload(textures[which][n].Get(), picture.data());
      beat();
    }
  }
  ComPtr<ID3D12Fence> gate;
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "CreateFence");
  Client c(gpu, s, {}, Wrong::none, 1'000'000'000 / rate);
  constexpr int kReadyFirst = 10;
  std::vector<PacePicture> all;
  int holds[TW_REASON_COUNT] = {};
  double worst_gate_ms = 0;
  const int per_scene = 2 * rate;
  const double start = now_ms() + 20;
  Bytes out;
  for (int i = 0; i < 12 * rate; ++i) {
    const double due = start + i * 1000.0 / rate;
    while (now_ms() < due) Sleep(1);
    const int which = i / per_scene % 2;
    PacePicture p;
    p.cut = i % per_scene == 0;
    p.pending = pending && i >= kReadyFirst;
    const uint64_t value = static_cast<uint64_t>(i) + 1;
    std::optional<tw::LateOpen> late;  // longer than the rescue of feed_texture, which says why
    if (p.pending) late.emplace([&gate, value] { gate->Signal(value); }, 2, 3000);
    c.feed_texture(textures[which][static_cast<uint64_t>(i) % kPictures].Get(),
                   p.cut && i > 0 ? kDiscontinuity : 0, p.pending ? gate.Get() : nullptr, value);
    if (late) {
      TW_CHECK(gate->GetCompletedValue() < value);  // it was pending
      late->returned();
    }
    c.drain();
    p.ready_ms = now_ms() - c.fed_at_ms;
    p.feed_ms = c.feed_ms;
    // Read back only just after a cut: it takes longer than a pair at this size.
    p.tween = c.take(out, i % per_scene <= 3);
    if (!p.tween) ++holds[c.reason < TW_REASON_COUNT ? c.reason : TW_REASON_NONE];
    if (late) {
      const double gate_ms = late->join();
      TW_CHECK(gate_ms >= 0);  // not by its safety end
      worst_gate_ms = std::max(worst_gate_ms, gate_ms);
    }
    if (p.tween && !out.empty()) p.clean = scene_clean(scene_extreme(s.luma(out), which + 1), which + 1);
    if (i > 2) all.push_back(p);  // the first three are holds: see begin()
    beat();
  }
  const PaceReport r = judge_pace(all);
  std::printf("%s 4K at %d pairs/s: %d tweens, p99 %.2f ms, longest tw_feed near a cut %.2f ms, %d missing, "
              "%d with the old scene%s\n",
              name_of(s), rate, r.tweens, r.p99_ms, r.worst_feed_ms, r.missing, r.dirty,
              decides ? "" : " (information only)");
  if (pending) {
    std::printf("pictures ready 2 ms after tw_feed returned (at most %.2f): %d. tw_feed of the first one "
                "%.2f ms (left out of what decides); of the others p99 %.2f ms, worst %.2f ms\n",
                worst_gate_ms, r.pending, r.first_pending_ms, r.pending_p99_ms, r.pending_worst_ms);
    std::printf("holds, the start included: first %d, discontinuity %d, gap %d, busy %d, late %d, engine %d, "
                "no reason %d\n",
                holds[TW_REASON_FIRST], holds[TW_REASON_DISCONTINUITY], holds[TW_REASON_GAP],
                holds[TW_REASON_BUSY], holds[TW_REASON_LATE], holds[TW_REASON_ENGINE],
                holds[TW_REASON_NONE]);
    TW_CHECK(r.pending == 12 * rate - kReadyFirst);
  }
  TW_CHECK(!decides || r.passes);
  TW_CHECK(r.dirty == 0);
}

// On WARP, and without a runtime: an answer, not a crash.
void test_unsupported() {
  TW_CHECK(tw::probe_amf_runtime(L"no-such-amf-runtime.dll") == TW_UNSUPPORTED);
  TW_CHECK(tw::probe_amf_runtime(L"kernel32.dll") == TW_UNSUPPORTED);  // without the two functions
  Gpu gpu(true);
  for (const uint32_t format : {TW_FORMAT_RGBA8, TW_FORMAT_NV12}) {
    tw_setup s = {};
    s.size = sizeof(s);
    s.width = 640;
    s.height = 360;
    s.format = format;
    s.color = TW_COLOR_SDR_BT709;
    s.engine = TW_ENGINE_AMF;
    s.device = gpu.device.Get();
    s.interval_ns = kInterval;
    for (int i = 0; i < 20; ++i) {
      tw_session* session = reinterpret_cast<tw_session*>(1);
      TW_CHECK(tw_open(&s, &session) == TW_UNSUPPORTED && session == nullptr);
    }
  }
  // The second component of a process is refused before it is made, not by the adapter.
  std::string said[2];
  for (std::string& text : said) {
    try {
      Client c(gpu, {});
    } catch (const std::exception& e) {
      text = e.what();
    }
  }
  TW_CHECK(said[0].starts_with("make_engine") && said[1].starts_with("more components"));
  TW_CHECK(tw::amf_version().empty());  // the runtime was not even loaded
  TW_CHECK(GetModuleHandleW(L"amfrt64.dll") == nullptr);
}

Shape shape_4k(uint32_t format) {
  Shape s;
  s.format = format;
  s.width = 3840;
  s.height = 2160;
  return s;
}

struct Case {
  std::string_view name;
  void (*run)();
  int components = 1;  // that the process may make
};
constexpr Case kCases[] = {
    {"unsupported", test_unsupported},
    {"smoke", test_smoke},
    {"flat_rgba8_super_on", [] { test_flat("rgba8_super_on"); }},
    {"flat_rgba8_super_off", [] { test_flat("rgba8_super_off"); }},
    {"flat_rgba8_high_on", [] { test_flat("rgba8_high_on"); }},
    {"flat_rgba8_high_off", [] { test_flat("rgba8_high_off"); }},
    {"flat_nv12_super_on", [] { test_flat("nv12_super_on"); }},
    {"flat_nv12_super_off", [] { test_flat("nv12_super_off"); }},
    {"flat_nv12_high_on", [] { test_flat("nv12_high_on"); }},
    {"flat_nv12_high_off", [] { test_flat("nv12_high_off"); }},
    {"flat_1000", test_flat_1000},
    {"motion_rgba8_super_on", [] { test_motion("rgba8_super_on"); }},
    {"motion_rgba8_super_off", [] { test_motion("rgba8_super_off"); }},
    {"motion_rgba8_high_on", [] { test_motion("rgba8_high_on"); }},
    {"motion_rgba8_high_off", [] { test_motion("rgba8_high_off"); }},
    {"motion_nv12_super_on", [] { test_motion("nv12_super_on"); }},
    {"motion_nv12_super_off", [] { test_motion("nv12_super_off"); }},
    {"motion_nv12_high_on", [] { test_motion("nv12_high_on"); }},
    {"motion_nv12_high_off", [] { test_motion("nv12_high_off"); }},
    {"motion_speed_4_0", [] { test_motion_speed(4, 0); }},
    {"motion_speed_16_0", [] { test_motion_speed(16, 0); }},
    {"motion_speed_32_0", [] { test_motion_speed(32, 0); }},
    {"motion_speed_m12_8", [] { test_motion_speed(-12, 8); }},
    {"motion_speed_2_0", [] { test_motion_speed(2, 0); }},
    {"motion_speed_6_0", [] { test_motion_speed(6, 0); }},
    {"motion_speed_m6_0", [] { test_motion_speed(-6, 0); }},
    {"motion_speed_10_0", [] { test_motion_speed(10, 0); }},
    {"motion_speed_3_0", [] { test_motion_speed(3, 0); }},
    {"motion_speed_m5_0", [] { test_motion_speed(-5, 0); }},
    {"motion_speed_7_3", [] { test_motion_speed(7, 3); }},
    // Information only.
    {"survey_noise8_super_1_0", test_survey},
    {"survey_noise8_super_2_0", test_survey},
    {"survey_noise8_super_3_0", test_survey},
    {"survey_noise8_super_4_0", test_survey},
    {"survey_noise8_super_5_0", test_survey},
    {"survey_noise8_super_6_0", test_survey},
    {"survey_noise8_super_7_0", test_survey},
    {"survey_noise8_super_8_0", test_survey},
    {"survey_noise8_super_9_0", test_survey},
    {"survey_noise8_super_10_0", test_survey},
    {"survey_noise8_super_12_0", test_survey},
    {"survey_noise8_super_14_0", test_survey},
    {"survey_noise8_super_m6_0", test_survey},
    {"survey_noise8_super_6_6", test_survey},
    {"survey_noise8_super_0_6", test_survey},
    {"survey_noise8_super_6_2", test_survey},
    {"survey_noise12_super_3_0", test_survey},
    {"survey_noise12_super_5_0", test_survey},
    {"survey_noise12_super_6_0", test_survey},
    {"survey_noise12_super_7_0", test_survey},
    {"survey_noise12_super_9_0", test_survey},
    {"survey_noise12_super_12_0", test_survey},
    {"survey_noise16_super_3_0", test_survey},
    {"survey_noise16_super_5_0", test_survey},
    {"survey_noise16_super_6_0", test_survey},
    {"survey_noise16_super_7_0", test_survey},
    {"survey_noise16_super_9_0", test_survey},
    {"survey_noise16_super_12_0", test_survey},
    {"survey_noise5_super_3_0", test_survey},
    {"survey_noise5_super_5_0", test_survey},
    {"survey_noise5_super_6_0", test_survey},
    {"survey_noise5_super_7_0", test_survey},
    {"survey_noise5_super_9_0", test_survey},
    {"survey_noise5_super_12_0", test_survey},
    {"survey_blocks_super_3_0", test_survey},
    {"survey_blocks_super_5_0", test_survey},
    {"survey_blocks_super_6_0", test_survey},
    {"survey_blocks_super_7_0", test_survey},
    {"survey_blocks_super_9_0", test_survey},
    {"survey_blocks_super_12_0", test_survey},
    {"survey_gradient_super_3_0", test_survey},
    {"survey_gradient_super_5_0", test_survey},
    {"survey_gradient_super_6_0", test_survey},
    {"survey_gradient_super_7_0", test_survey},
    {"survey_gradient_super_9_0", test_survey},
    {"survey_gradient_super_12_0", test_survey},
    {"survey_sum_super_3_0", test_survey},
    {"survey_sum_super_5_0", test_survey},
    {"survey_sum_super_6_0", test_survey},
    {"survey_sum_super_7_0", test_survey},
    {"survey_sum_super_9_0", test_survey},
    {"survey_sum_super_12_0", test_survey},
    {"survey_noise8_high_5_0", test_survey},
    {"survey_noise8_high_6_0", test_survey},
    {"survey_noise8_high_7_0", test_survey},
    {"survey_noise12_high_5_0", test_survey},
    {"survey_noise12_high_6_0", test_survey},
    {"survey_noise12_high_7_0", test_survey},
    {"survey_blocks_high_5_0", test_survey},
    {"survey_blocks_high_6_0", test_survey},
    {"survey_blocks_high_7_0", test_survey},
    {"survey_noise8_super_3_0_1080", test_survey},
    {"survey_noise8_super_5_0_1080", test_survey},
    {"survey_noise8_super_6_0_1080", test_survey},
    {"survey_noise8_super_7_0_1080", test_survey},
    {"history_rgba8_discontinuity_12", [] { test_history_case({}, 1, 2, "discontinuity", false); }},
    {"history_rgba8_discontinuity_12_gated", [] { test_history_case({}, 1, 2, "discontinuity", true); }},
    {"history_rgba8_discontinuity_21", [] { test_history_case({}, 2, 1, "discontinuity", false); }},
    {"history_rgba8_discontinuity_21_gated", [] { test_history_case({}, 2, 1, "discontinuity", true); }},
    {"history_rgba8_gap_12", [] { test_history_case({}, 1, 2, "gap", false); }},
    {"history_rgba8_gap_12_gated", [] { test_history_case({}, 1, 2, "gap", true); }},
    {"history_rgba8_gap_21", [] { test_history_case({}, 2, 1, "gap", false); }},
    {"history_rgba8_gap_21_gated", [] { test_history_case({}, 2, 1, "gap", true); }},
    {"history_rgba8_busy_12", [] { test_history_case({}, 1, 2, "busy", false); }},
    {"history_rgba8_busy_12_gated", [] { test_history_case({}, 1, 2, "busy", true); }},
    {"history_rgba8_busy_21", [] { test_history_case({}, 2, 1, "busy", false); }},
    {"history_rgba8_busy_21_gated", [] { test_history_case({}, 2, 1, "busy", true); }},
    {"history_nv12_discontinuity_12", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 1, 2, "discontinuity", false); }},
    {"history_nv12_discontinuity_12_gated", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 1, 2, "discontinuity", true); }},
    {"history_nv12_discontinuity_21", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 2, 1, "discontinuity", false); }},
    {"history_nv12_discontinuity_21_gated", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 2, 1, "discontinuity", true); }},
    {"history_nv12_gap_12", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 1, 2, "gap", false); }},
    {"history_nv12_gap_12_gated", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 1, 2, "gap", true); }},
    {"history_nv12_gap_21", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 2, 1, "gap", false); }},
    {"history_nv12_gap_21_gated", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 2, 1, "gap", true); }},
    {"history_nv12_busy_12", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 1, 2, "busy", false); }},
    {"history_nv12_busy_12_gated", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 1, 2, "busy", true); }},
    {"history_nv12_busy_21", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 2, 1, "busy", false); }},
    {"history_nv12_busy_21_gated", [] { test_history_case({TW_FORMAT_NV12, 640, 360}, 2, 1, "busy", true); }},
    {"history_4k_rgba8", [] { test_history_case(shape_4k(TW_FORMAT_RGBA8), 1, 2, "discontinuity", false); }},
    {"history_4k_nv12", [] { test_history_case(shape_4k(TW_FORMAT_NV12), 1, 2, "discontinuity", false); }},
    {"feed_cpu_rgba8", [] { test_feed_cpu(TW_FORMAT_RGBA8); }},
    {"feed_cpu_nv12", [] { test_feed_cpu(TW_FORMAT_NV12); }},
    {"pace_30_rgba8", [] { test_pace(TW_FORMAT_RGBA8, 30, true); }},
    {"pace_30_nv12", [] { test_pace(TW_FORMAT_NV12, 30, true); }},
    {"pace_30_pending_rgba8", [] { test_pace(TW_FORMAT_RGBA8, 30, true, true); }},
    {"pace_30_pending_nv12", [] { test_pace(TW_FORMAT_NV12, 30, true, true); }},
    {"repeat_rgba8", [] { test_repeat(TW_FORMAT_RGBA8); }, 2},
    {"repeat_nv12", [] { test_repeat(TW_FORMAT_NV12); }, 2},
    // Only with somebody watching: run_hardware.py wants --attended for these.
    {"pace_60_rgba8", [] { test_pace(TW_FORMAT_RGBA8, 60, false); }},
    {"overwrite_rgba8", [] { test_overwrite({}, 60); }, 2},
    {"overwrite_nv12", [] { test_overwrite({TW_FORMAT_NV12, 640, 360}, 60); }, 2},
    {"overwrite_4k_rgba8", [] { test_overwrite(shape_4k(TW_FORMAT_RGBA8), 8); }, 2},
    {"overwrite_4k_nv12", [] { test_overwrite(shape_4k(TW_FORMAT_NV12), 8); }, 2},
    {"flat_wrong", test_flat_wrong, 4},
    {"motion_wrong", test_motion_wrong, 2},
    {"two_sessions", test_two_sessions, 4},
    {"open_close", test_open_close, 100},
    {"close", test_close, 4},
    {"lost", test_lost},
};

// The name of every survey case says what it is, so that its run cannot end with "no such survey".
consteval bool survey_names_are_good() {
  constexpr std::string_view kPrefix = "survey_";
  for (const Case& c : kCases) {
    if (c.name.starts_with(kPrefix) != (c.run == test_survey)) return false;
    if (c.run == test_survey && (c.components != 1 || !parse_survey(c.name.substr(kPrefix.size())))) return false;
  }
  return true;
}
static_assert(survey_names_are_good());

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string_view name = argc > 1 ? argv[1] : "";
  bool hardware = false;
  for (int i = 2; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--debug-layer") g_debug = true;
    if (std::string_view(argv[i]) == "--trace") g_trace = true;
    if (std::string_view(argv[i]) == "hardware") hardware = true;
  }
  if (!hardware && name != "unsupported") {
    std::fputs("usage: amf_alignment_test <case> --adapter hardware [--debug-layer] [--trace]\n",
               stderr);
    return 2;
  }
  if (name != "unsupported" && !tw::gpu_allowed()) return tw::kExitGpuNotAllowed;
  if (g_debug) {
    ComPtr<ID3D12Debug> layer;
    if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)))) return 2;
    layer->EnableDebugLayer();
  }
  const tw::Handle thread(CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr));
  for (const Case& c : kCases) {
    if (c.name != name) continue;
    beat();
    g_components = c.components;
    g_case = c.name;
    try {
      c.run();
    } catch (const std::exception& e) {
      std::fprintf(stderr, "%s\n", e.what());
      TW_CHECK(!"the test could not go on");
    }
    // Not a plain return: after a failure, or on purpose, GPU objects may still be in use.
    std::fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(TW_CHECK_RESULT()));
  }
  std::fputs("unknown case\n", stderr);
  return 2;
}
