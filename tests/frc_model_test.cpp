// The FRC engine and the session, on WARP, with a fake component in the place of AMF. The fake does real
// D3D12 work behind a gate that the test opens, keeps one picture of history, and flags every
// use of it that AMF does not document as safe. Usage: frc_model_test <case>. Never a hardware GPU.

#include <d3d12sdklayers.h>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <core/D3D12AMF.h>

#include "bench_gpu.h"
#include "check.h"
#include "core/copy.h"
#include "core/session.h"
#include "engines/frc.h"
#include "engines/frc_trace.h"
#include "gate_rescue.h"

namespace {

using Microsoft::WRL::ComPtr;
using tw::FrcStatus;
using tw::FrcSurface;
using tw::bench::Gpu;
using tw::bench::must;

constexpr uint32_t kSize = 16;
constexpr uint64_t kColors = 200;
constexpr int64_t kInterval = 100;
constexpr int64_t kDelay = 1000;

class Random {
 public:
  explicit Random(uint32_t seed) : state_(seed * 2654435761u + 1) {}
  uint32_t pick(uint32_t n) {
    state_ ^= state_ << 13;
    state_ ^= state_ >> 17;
    state_ ^= state_ << 5;
    return state_ % n;
  }

 private:
  uint32_t state_;
};

struct Use {
  ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;
  bool passed() const { return fence == nullptr || fence->GetCompletedValue() >= value; }
};

Use use_of(ID3D12Resource* r) {
  Use use;
  ComPtr<IUnknown> unknown;
  UINT size = sizeof(IUnknown*);
  must(r->GetPrivateData(AMFFenceGUID, &size, unknown.GetAddressOf()), "AMFFenceGUID");
  must(unknown.As(&use.fence), "fence");
  size = sizeof(use.value);
  must(use.fence->GetPrivateData(AMFFenceValueGUID, &size, &use.value), "AMFFenceValueGUID");
  return use;
}

struct Flags {
  int two_pending = 0;    // a submit while the one before waits for the GPU
  int released = 0;       // a texture or surface let go with an open use
  int overwritten = 0;    // a texture given again with an open use
  int not_idle = 0;       // reinit, terminate or the end with an open use
  int out_of_outputs = 0;
  int queries = 0;        // not one query for each submit
  int total() const {
    return two_pending + released + overwritten + not_idle + out_of_outputs + queries;
  }
  void print(const char* what) const {
    std::printf("%s: two pending %d, released %d, overwritten %d, not idle %d, outputs %d, queries %d\n",
                what, two_pending, released, overwritten, not_idle, out_of_outputs, queries);
  }
};

// Counts it, and says the first ones at once: a wrong engine often ends the test before its summary.
void raise(int& count, const char* what) {
  if (++count <= 3) std::fprintf(stderr, "flagged: %s\n", what);
}

// The fake component. Outlives the engine, so that it can see what the engine does at its end.
struct Fake {
  struct Input {
    ComPtr<ID3D12Resource> texture;  // one reference, so that a release shows as "only ours left"
    Use done;                        // its own GPU work
    Use next;                        // the output of a later submit
    bool taken = false;
    int held = 0;         // outputs to come until the component lets its reference go
    bool surface = true;  // the engine still has it
    bool open = true;
  };
  struct Output {
    ComPtr<ID3D12Resource> texture;
    Use done, consumer;
    bool lent = false;
  };

  Fake(Gpu& g, uint32_t seed) : gpu(g), random(seed) {
    D3D12_COMMAND_QUEUE_DESC desc = {};
    desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    must(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "queue");
    must(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&slow_queue)), "queue");
    must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&late)), "fence");
    must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "fence");
    must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "fence");
    for (Output& o : outputs) {
      o.texture = gpu.make_texture(kSize, kSize, TW_FORMAT_RGBA8);
      ComPtr<ID3D12Fence> fence;
      const uint64_t zero = 0;
      const UINT common = D3D12_RESOURCE_STATE_COMMON;
      must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence)), "fence");
      must(fence->SetPrivateData(AMFFenceValueGUID, sizeof(zero), &zero), "value");
      must(o.texture->SetPrivateDataInterface(AMFFenceGUID, fence.Get()), "fence");
      must(o.texture->SetPrivateData(AMFResourceStateGUID, sizeof(common), &common), "state");
    }
  }

  // An input is open from its submit until the GPU passed its own work, all that read it later as
  // history, and the output of a later submit, and the component has let its reference go.
  bool is_open(Input& i) const {
    if (i.open && i.held == 0 && i.done.passed() && (!i.taken ? true : i.next.fence != nullptr && i.next.passed())) {
      i.open = false;
    }
    return i.open;
  }
  bool idle() const {
    for (const Input& i : inputs) {
      if (!i.done.passed()) return false;
    }
    for (const Output& o : outputs) {
      if (o.lent && (!o.done.passed() || !o.consumer.passed())) return false;
    }
    return true;
  }
  // Only the reference of the fake is left on a texture the GPU will still use.
  void look() {
    publish();
    for (Input& i : inputs) {
      if (!is_open(i)) continue;
      i.texture->AddRef();
      if (i.texture->Release() <= 1) {
        raise(flags.released, "released");
        i.open = false;
      }
    }
    inputs.erase([this](Input& i) { return !is_open(i) && !i.surface; });
  }
  // References to the output that the fake does not have itself.
  ULONG references(const Output& o) const {
    o.texture->AddRef();
    return o.texture->Release() - 1;
  }
  // The component is about to end: nobody may still have one of its textures.
  void check_outputs() {
    for (const Output& o : outputs) {
      if (references(o) != 0) raise(flags.released, "an output is still referenced");
    }
  }
  void close_all() {
    if (!idle()) raise(flags.not_idle, "not_idle");
    check_outputs();
    for (Input& i : inputs) {
      i.open = false;
      i.held = 0;
    }
    history.Reset();
    seen = 0;
    ended = stuck = false;
  }
  // The values that the component had not said yet.
  void publish() {
    for (const Use& use : unsaid) say(use);
    unsaid.clear();
  }
  static void say(const Use& use) {
    must(use.fence->SetPrivateData(AMFFenceValueGUID, sizeof(use.value), &use.value), "value");
  }

  struct Surface : FrcSurface {
    Surface(std::shared_ptr<Fake> f, Input* i, Output* o) : fake(std::move(f)), input(i), output(o) {}
    ~Surface() override {
      if (input != nullptr) {
        if (fake->is_open(*input)) raise(fake->flags.released, "released");
        input->surface = false;
      } else {
        if (!output->done.passed() || !output->consumer.passed()) raise(fake->flags.released, "released");
        output->lent = false;
      }
    }
    ID3D12Resource* texture() const override {
      return input != nullptr ? input->texture.Get() : output->texture.Get();
    }
    unsigned long references() const override {
      return input != nullptr && input->held > 0 ? 2 : 1;
    }
    std::shared_ptr<Fake> fake;
    Input* input;
    Output* output;
  };

  void barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r, UINT from, UINT to) {
    if (from == to) return;
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                    static_cast<D3D12_RESOURCE_STATES>(from), static_cast<D3D12_RESOURCE_STATES>(to)};
    list->ResourceBarrier(1, &b);
  }
  UINT state_of(ID3D12Resource* r) {
    UINT state = 0, size = sizeof(state);
    must(r->GetPrivateData(AMFResourceStateGUID, &size, &state), "state");
    return state;
  }
  // Half of it is the history, half is the new picture, read from the textures when the gate opens.
  void work(ID3D12Resource* current, Output* out) {
    constexpr UINT kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    must(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)),
         "allocator");
    must(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                       IID_PPV_ARGS(&list)),
         "list");
    ID3D12Resource* left = history != nullptr ? history.Get() : current;
    ID3D12Resource* right = seen == 1 ? left : current;  // the second picture: a copy of the first
    if (out != nullptr) {
      barrier(list.Get(), out->texture.Get(), state_of(out->texture.Get()),
              D3D12_RESOURCE_STATE_COPY_DEST);
    }
    const UINT current_state = state_of(current);
    barrier(list.Get(), current, current_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (left != current) {
      barrier(list.Get(), left, state_of(left), D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    for (UINT half = 0; out != nullptr && half < 2; ++half) {
      D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
      to.pResource = out->texture.Get();
      from.pResource = half == 0 ? left : right;
      const D3D12_BOX box = {half * kSize / 2, 0, 0, (half + 1) * kSize / 2, kSize, 1};
      list->CopyTextureRegion(&to, box.left, 0, 0, &from, &box);
    }
    barrier(list.Get(), current, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
    if (left != current) barrier(list.Get(), left, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
    if (out != nullptr) {
      barrier(list.Get(), out->texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kRead);
    }
    must(list->Close(), "Close");
    const auto wait = [&](ID3D12Resource* r) {
      const Use use = use_of(r);
      must(queue->Wait(use.fence.Get(), use.value), "Wait");
    };
    wait(current);
    if (left != current) wait(left);
    if (out != nullptr) wait(out->texture.Get());
    must(queue->Wait(gate.Get(), ++gated), "Wait");
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    const auto signal = [&](ID3D12Resource* r) {
      Use use = use_of(r);
      ++use.value;
      const bool output = out != nullptr && r == out->texture.Get();
      if (raised == Raised::at_once || (raised == Raised::inputs_late && output)) {
        say(use);
      } else {
        unsaid.push_back(use);
      }
      must(r->SetPrivateData(AMFResourceStateGUID, sizeof(kRead), &kRead), "state");
      ID3D12CommandQueue* on = queue.Get();
      if (late_history && r == left && left != current) {  // ends after everything else
        on = slow_queue.Get();
        must(on->Wait(gate.Get(), gated), "Wait");
        must(on->Wait(late.Get(), ++lated), "Wait");
      }
      must(on->Signal(use.fence.Get(), use.value), "Signal");
      return use;
    };
    signal(current);
    if (left != current) {
      const Use use = signal(left);
      for (Input& i : inputs) {
        if (i.texture.Get() == left && i.surface) i.done = use;
      }
    }
    if (out != nullptr) out->done = signal(out->texture.Get());
    must(queue->Signal(done.Get(), ++done_value), "Signal");
    kept.push_back({allocator, list, done_value});
    while (kept.front().value <= done->GetCompletedValue()) kept.pop_front();
  }

  FrcStatus submit(std::shared_ptr<Fake> self, ID3D12Resource* texture,
                   std::unique_ptr<FrcSurface>& surface) {
    ++calls;
    if (done->GetCompletedValue() < done_value) raise(flags.two_pending, "two_pending");
    if (to_query) raise(flags.queries, "queries");
    look();
    for (Input& i : inputs) {
      if (i.texture.Get() == texture && is_open(i)) raise(flags.overwritten, "overwritten");
    }
    inputs.emplace_back();
    Input& input = inputs.back();
    input.texture = texture;
    input.done = use_of(texture);
    surface = std::make_unique<Surface>(std::move(self), &input, nullptr);
    if (lost) return FrcStatus::failed;
    if (ended || always_eof) return FrcStatus::eof;
    const uint32_t fault = faults ? random.pick(100) : 99;
    if (fault < 2 || stuck) {
      stuck = full_sticks;
      return ++full, FrcStatus::full;
    }
    if (fault < 3) return ended = true, FrcStatus::eof;
    if (fault < 4 && fail) return ++failures, FrcStatus::failed;
    if (fault < 5) return ++repeats, FrcStatus::none;  // not taken, whatever it said
    to_query = true;
    next = FrcStatus::ok;
    if (fault < 8) next = FrcStatus::none;
    if (fault == 8) next = FrcStatus::eof;
    if (fault == 9 && fail) next = FrcStatus::failed;
    input.taken = true;
    produced = nullptr;
    if (next == FrcStatus::ok) {
      for (Output& o : outputs) {
        if (!o.lent) produced = &o;
      }
      if (produced == nullptr) {
        raise(flags.out_of_outputs, "out_of_outputs");
        next = FrcStatus::failed;
      }
    }
    work(texture, produced);
    input.done = {done, done_value};
    input.held = holds;
    if (produced != nullptr) {
      for (Input& i : inputs) {
        if (&i == &input || !i.taken) continue;
        if (i.next.fence == nullptr || i.held > 0) i.next = produced->done;
        if (i.held > 0) --i.held;
      }
    }
    history = texture;
    ++seen;
    return FrcStatus::ok;
  }

  FrcStatus query(std::shared_ptr<Fake> self, std::unique_ptr<FrcSurface>& output) {
    if (!to_query) raise(flags.queries, "queries");
    to_query = stuck = false;
    if (raised == Raised::in_query) publish();
    if (next == FrcStatus::ok) {
      produced->lent = true;
      produced->consumer = {};
      output = std::make_unique<Surface>(std::move(self), nullptr, produced);
      ++given;
    } else if (next == FrcStatus::eof) {
      ended = true;
    } else if (next == FrcStatus::none) {
      ++repeats;
    } else {
      ++failures;
    }
    return next;
  }

  // What the session will do with the output of the last submit ends at this value.
  void consumed_at(ID3D12Fence* fence, uint64_t value) {
    if (produced != nullptr && produced->lent) produced->consumer = {fence, value};
  }
  void open_gate(bool late_too = true) {
    look();
    must(gate->Signal(gated), "Signal");
    if (late_too) must(late->Signal(lated), "Signal");
  }
  bool pending() const {
    return done->GetCompletedValue() < done_value || late->GetCompletedValue() < lated;
  }
  // Also of what ends on the other queue.
  void settle() {
    open_gate();
    drain();
    for (int i = 0; i < 2000 && !idle(); ++i) Sleep(1);
    if (!idle()) throw std::runtime_error("the fake did not settle");
  }
  void drain() { tw::bench::wait_fence(gpu.device.Get(), done.Get(), done_value); }

  Gpu& gpu;
  Random random;
  ComPtr<ID3D12CommandQueue> queue, slow_queue;
  ComPtr<ID3D12Fence> gate, done, late;
  uint64_t gated = 0, done_value = 0, lated = 0;
  struct Kept {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    uint64_t value;
  };
  std::deque<Kept> kept;
  // Never moved: the surfaces point into it. Entries are erased only when nothing points to them.
  class List {
   public:
    Input& back() { return *items_.back(); }
    void emplace_back() { items_.push_back(std::make_unique<Input>()); }
    template <typename F>
    void erase(F&& f) {
      std::erase_if(items_, [&](const std::unique_ptr<Input>& i) { return f(*i); });
    }
    struct It {
      std::vector<std::unique_ptr<Input>>::const_iterator i;
      Input& operator*() const { return **i; }
      It& operator++() { return ++i, *this; }
      bool operator!=(const It& other) const { return i != other.i; }
    };
    It begin() const { return {items_.begin()}; }
    It end() const { return {items_.end()}; }

   private:
    std::vector<std::unique_ptr<Input>> items_;
  };
  List inputs;
  Output outputs[3];
  Output* produced = nullptr;
  ComPtr<ID3D12Resource> history;
  int holds = 0;  // the component has a reference to an input until this many outputs came after it
  bool late_history = false;  // the work on the history ends behind a gate of its own
  // When the component says the new value of a fence. The last two: after QueryOutput returned, that is at
  // the next look(), and of the inputs only or of the output as well.
  enum class Raised { at_once, in_query, inputs_late, all_late } raised = Raised::at_once;
  std::vector<Use> unsaid;
  bool full_sticks = false, stuck = false;  // full until a query, or reinit
  bool remove_in_create = false;
  bool always_eof = false;
  bool faults = false, fail = false, lost = false;
  bool ended = false, to_query = false;
  FrcStatus next = FrcStatus::ok;
  int seen = 0, calls = 0, given = 0, full = 0, repeats = 0, failures = 0, reinits = 0;
  bool terminated = false, alive = true;
  Flags flags;
};

class Component : public tw::FrcComponent {
 public:
  explicit Component(std::shared_ptr<Fake> f) : fake_(std::move(f)) {}
  ~Component() override {
    if (!fake_->idle()) raise(fake_->flags.not_idle, "not_idle");
    fake_->check_outputs();
    fake_->alive = false;
  }
  tw_status create() override {
    ComPtr<ID3D12Device5> device;
    if (fake_->remove_in_create) {
      must(fake_->gpu.device.As(&device), "ID3D12Device5");
      device->RemoveDevice();
    }
    return TW_OK;
  }
  FrcStatus submit(ID3D12Resource* t, std::unique_ptr<FrcSurface>& s) override {
    return fake_->submit(fake_, t, s);
  }
  FrcStatus query(std::unique_ptr<FrcSurface>& o) override { return fake_->query(fake_, o); }
  FrcStatus reinit() override {
    ++fake_->reinits;
    fake_->close_all();
    return FrcStatus::ok;
  }
  void terminate() override {
    fake_->close_all();
    fake_->terminated = true;
  }

 private:
  std::shared_ptr<Fake> fake_;
};

tw_setup make_setup(Gpu& gpu) {
  tw_setup s = {};
  s.size = sizeof(s);
  s.width = s.height = kSize;
  s.format = TW_FORMAT_RGBA8;
  s.color = TW_COLOR_SDR_BT709;
  s.engine = TW_ENGINE_AMF;
  s.device = gpu.device.Get();
  s.interval_ns = kInterval;
  s.delay_ns = kDelay;
  return s;
}

uint8_t color(uint64_t id) { return static_cast<uint8_t>(id % kColors + 10); }

struct Pictures {
  explicit Pictures(Gpu& gpu) {
    std::vector<uint8_t> bytes(kSize * kSize * 4);
    for (uint64_t i = 0; i < kColors; ++i) {
      std::fill(bytes.begin(), bytes.end(), color(i));
      textures.push_back(gpu.make_texture(kSize, kSize, TW_FORMAT_RGBA8));
      gpu.upload(textures.back().Get(), bytes.data());
    }
  }
  ID3D12Resource* of(uint64_t id) const { return textures[id % kColors].Get(); }
  std::vector<ComPtr<ID3D12Resource>> textures;
};

struct Totals {
  Flags flags;
  int tweens = 0, holds[TW_REASON_COUNT] = {}, full = 0, repeats = 0, failures = 0, reinits = 0,
      bad = 0, results = 0, timeouts = 0, early = 0;
};

enum class End { open_gate, closed_gate };

class Run {
 public:
  Run(Gpu& gpu, const Pictures& pictures, uint32_t seed, bool fail, Totals& totals,
      Fake::Raised raised = Fake::Raised::at_once, bool full_sticks = false)
      : gpu_(gpu), pictures_(pictures), random_(seed), totals_(totals),
        fake_(std::make_shared<Fake>(gpu, seed)) {
    fake_->faults = seed % 4 != 0;
    fake_->fail = fail;
    fake_->holds = static_cast<int>(seed % 3);
    fake_->late_history = seed % 5 < 2;
    fake_->raised = raised;
    fake_->full_sticks = full_sticks;
    must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&host_)), "fence");
    const tw_setup setup = make_setup(gpu);
    std::unique_ptr<tw::Engine> engine;
    must(tw::make_frc_engine(setup, std::make_unique<Component>(fake_), engine), "engine",
         setup.device);
    must(tw::open_session(&setup, std::move(engine), &session_), "session", setup.device);
  }

  void run(int steps, End end) {
    for (int i = 0; i < steps && !ended_; ++i) step();
    if (!ended_) {
      for (const tw_tween& t : taken_) {
        TW_CHECK(tw_give_back(session_, &t, nullptr, 0) == TW_OK);
      }
      taken_.clear();
    }
    tw_stats stats = {};
    stats.size = sizeof(stats);
    const bool failed = ended_;
    if (!failed) {
      TW_CHECK(tw_stats_read(session_, &stats) == TW_OK);
      if (stats.accepted != fed_.size()) wrong(__LINE__);
      // One result per accepted picture: taken so far, plus those that wait.
      if (results_ + stats.waiting != fed_.size()) wrong(__LINE__);
    }
    const bool pending = fake_->pending();
    const bool late = fake_->raised == Fake::Raised::inputs_late || fake_->raised == Fake::Raised::all_late;
    if (end == End::open_gate || !pending) open(late);
    if (late) fake_->settle();  // the session does not wait for what it was not told
    const tw_status closed = tw_close(std::exchange(session_, nullptr));
    if (failed) {
      TW_CHECK(closed == TW_FAILED && fake_->alive && !fake_->terminated);
    } else if (end == End::open_gate || !pending) {
      TW_CHECK(closed == TW_OK && !fake_->alive && fake_->terminated);
    } else {
      TW_CHECK(closed == TW_TIMEOUT && fake_->alive && !fake_->terminated);
      ++totals_.timeouts;
    }
    open(true);
    fake_->look();
    const Flags& f = fake_->flags;
    totals_.flags.two_pending += f.two_pending;
    totals_.flags.released += f.released;
    totals_.flags.overwritten += f.overwritten;
    totals_.flags.not_idle += f.not_idle;
    totals_.flags.out_of_outputs += f.out_of_outputs;
    totals_.flags.queries += f.queries;
    totals_.full += fake_->full;
    totals_.repeats += fake_->repeats;
    totals_.failures += fake_->failures;
    totals_.reinits += fake_->reinits;
    totals_.results += static_cast<int>(results_);
  }

 private:
  void wrong(int line) {
    ++totals_.bad;
    std::fprintf(stderr, "line %d: wrong; %zu fed, %zu results, %d failures\n", line, fed_.size(), results_, fake_->failures);
  }

  void step() {
    fake_->look();
    switch (random_.pick(14)) {
      case 0:
      case 1:
      case 2:
      case 3: feed(); break;
      case 4:
      case 5:
      case 6: take(); break;
      case 7:
        give_back();
        break;
      case 8: fake_->open_gate(false); break;
      default: open(true); break;
    }
  }

  void open(bool wait) {
    must(host_->Signal(host_value_), "Signal");
    fake_->open_gate();
    if (!wait) return;
    fake_->drain();
    if (last_.fence != nullptr) {
      tw::bench::wait_fence(gpu_.device.Get(), last_.fence.Get(), last_.value);
    }
  }

  void feed() {
    tw_picture p = {};
    p.size = sizeof(p);
    const uint32_t what = random_.pick(100);
    if (what < 6) p.flags = TW_PICTURE_DISCONTINUITY;
    if (what >= 6 && what < 10) time_ += 3 * kInterval;  // a gap
    if (what >= 10 && what < 18) p.flags = TW_PICTURE_REPEAT;
    p.id = next_id_++;
    p.texture = pictures_.of(p.id);
    p.ready_fence = host_.Get();
    p.ready_value = random_.pick(4) == 0 ? ++host_value_ : 0;  // ready only when the gate opens
    p.time_ns = time_ += kInterval;
    tw_release r = {};
    r.size = sizeof(r);
    const int calls = fake_->calls;
    const tw_status status = tw_feed(session_, &p, &r);
    const bool submitted = fake_->calls != calls;
    if (fake_->calls > calls + 1) wrong(__LINE__);  // one submit for each pair, at most
    if (r.fence != nullptr) {
      last_ = {r.fence, r.value + (submitted && status == TW_OK ? 1 : 0)};
      if (submitted) fake_->consumed_at(r.fence, r.value + 1);
    }
    if (status == TW_OK && r.fence != nullptr) fed_.push_back(p.id);
    if (status == TW_FAILED && fake_->failures > 0) {
      ended_ = true;
    } else if (status != TW_OK && status != TW_FULL) {
      wrong(__LINE__);
      ended_ = true;
    }
  }

  void take() {
    tw_tween t = {};
    t.size = sizeof(t);
    // Often at once, sometimes too late.
    const int64_t now = random_.pick(12) == 0 ? time_ + 3'000'000 : 0;
    const tw_status status = tw_take(session_, now, &t);
    if (status == TW_EMPTY || status == TW_NOT_READY) return;
    if (status != TW_OK && status != TW_HOLD) {
      wrong(__LINE__);
      return;
    }
    if (results_ >= fed_.size() || t.b_id != fed_[results_] ||
        (results_ > 0 && t.a_id != fed_[results_ - 1])) {
      wrong(__LINE__);  // not one result for each picture, in order
    }
    ++results_;
    ++totals_.holds[t.reason];
    if (status == TW_HOLD) return;
    ++totals_.tweens;
    uint8_t bytes[kSize * kSize * 4] = {};
    gpu_.download(t.texture, bytes);
    for (uint32_t i = 0; i < sizeof(bytes); ++i) {
      const uint64_t want = i / 4 % kSize < kSize / 2 ? t.a_id : t.b_id;
      if (bytes[i] == color(want)) continue;
      // Of another pair, of both sides of a cut, or overwritten. Or copied before it was complete: the
      // limit in frc.cpp.
      if (fake_->raised == Fake::Raised::all_late) {
        ++totals_.early;
      } else {
        wrong(__LINE__);
      }
      break;
    }
    taken_.push_back(t);
  }

  void give_back() {
    if (taken_.empty()) return;
    const size_t i = random_.pick(static_cast<uint32_t>(taken_.size()));
    const bool later = random_.pick(2) == 0;
    if (later) ++host_value_;
    TW_CHECK(tw_give_back(session_, &taken_[i], later ? host_.Get() : nullptr,
                          later ? host_value_ : 0) == TW_OK);
    taken_.erase(taken_.begin() + static_cast<std::ptrdiff_t>(i));
  }

  Gpu& gpu_;
  const Pictures& pictures_;
  Random random_;
  Totals& totals_;
  std::shared_ptr<Fake> fake_;
  ComPtr<ID3D12Fence> host_;
  uint64_t host_value_ = 0;
  tw_session* session_ = nullptr;
  uint64_t next_id_ = 1;
  int64_t time_ = 0;
  std::vector<uint64_t> fed_;
  size_t results_ = 0;
  std::vector<tw_tween> taken_;
  Use last_;
  bool ended_ = false;
};

void test_model() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  Totals t;
  int steps = 0;
  Random lengths(99);
  for (uint32_t seed = 1; seed <= 40; ++seed) {
    // Closed at any point. Three times with the gate shut, which takes the 2 s of tw_close.
    const int length = 20 + static_cast<int>(lengths.pick(seed % 3 == 0 ? 60 : 500));
    Run(gpu, pictures, seed, false, t).run(length, seed % 6 == 1 ? End::closed_gate : End::open_gate);
    steps += length;
  }
  for (uint32_t seed = 101; seed <= 130; ++seed) {  // these end in a failure, mostly
    Run(gpu, pictures, seed, true, t).run(200, End::open_gate);
  }
  t.flags.print("model");
  std::printf("%d steps or more, %d results, %d tweens; first %d, cut %d, gap %d, busy %d, late %d, engine %d; "
              "full %d, repeat %d, failed %d, reinit %d, closed shut %d, wrong %d\n",
              steps, t.results, t.tweens, t.holds[1], t.holds[2], t.holds[3], t.holds[4], t.holds[5],
              t.holds[6], t.full, t.repeats, t.failures, t.reinits, t.timeouts, t.bad);
  TW_CHECK(t.flags.total() == 0);
  TW_CHECK(t.bad == 0);
  // The walk reached every case.
  TW_CHECK(steps > 5000 && t.tweens > 100 && t.full > 5 && t.repeats > 10 && t.failures > 5);
  TW_CHECK(t.reinits > 5 && t.timeouts >= 1);
  for (int i = TW_REASON_FIRST; i < TW_REASON_COUNT; ++i) TW_CHECK(t.holds[i] > 10);
}

// A component less kind than the one of the model: the values of the fences come late, or `full` stays.
// Nothing is ever let go, reused or submitted too early.
void test_unkind() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  for (const auto raised : {Fake::Raised::in_query, Fake::Raised::inputs_late, Fake::Raised::all_late}) {
    Totals t;
    for (uint32_t seed = 1; seed <= 20; ++seed) {
      Run(gpu, pictures, seed, false, t, raised).run(150, End::open_gate);
    }
    t.flags.print("values late");
    std::printf("%d tweens, %d of them copied too early, reinit %d, wrong %d\n", t.tweens, t.early,
                t.reinits, t.bad);
    TW_CHECK(t.flags.total() == 0 && t.bad == 0 && t.tweens > 50);
    if (raised == Fake::Raised::all_late) TW_CHECK(t.early > 0);  // the limit in frc.cpp is real
  }
  Totals t;
  for (uint32_t seed = 1; seed <= 20; ++seed) {
    Run(gpu, pictures, seed, false, t, Fake::Raised::at_once, true).run(300, End::open_gate);
  }
  t.flags.print("full stays");
  std::printf("%d tweens, full %d, reinit %d, wrong %d\n", t.tweens, t.full, t.reinits, t.bad);
  TW_CHECK(t.flags.total() == 0 && t.bad == 0);
  TW_CHECK(t.tweens > 50 && t.full > 20 && t.reinits > 5);
}

// The table in frc.cpp, row by row: h is a hold of the engine, T a tween.
void test_table() {
  ComPtr<ID3D12Debug> layer;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)))) layer->EnableDebugLayer();
  Gpu gpu(true);
  ComPtr<ID3D12InfoQueue> messages;
  std::puts(SUCCEEDED(gpu.device.As(&messages)) ? "debug layer on" : "no debug layer");
  const Pictures pictures(gpu);
  const auto fake = std::make_shared<Fake>(gpu, 1);
  const tw_setup setup = make_setup(gpu);
  std::unique_ptr<tw::Engine> engine;
  must(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine), "engine", setup.device);
  tw_session* session = nullptr;
  must(tw::open_session(&setup, std::move(engine), &session), "session", setup.device);
  std::string got;
  int64_t time = 0;
  uint64_t id = 0;
  const std::string script = "......c..g...";
  for (const char what : script) {
    if (what == 'g') time += 3 * kInterval;
    tw_picture p = {};
    p.size = sizeof(p);
    p.flags = what == 'c' ? TW_PICTURE_DISCONTINUITY : 0;
    p.id = id++;
    p.texture = pictures.of(p.id);
    p.ready_fence = gpu.fence.Get();
    p.time_ns = time += kInterval;
    tw_release r = {};
    r.size = sizeof(r);
    const int calls = fake->calls;
    TW_CHECK(tw_feed(session, &p, &r) == TW_OK);
    const uint64_t done = r.value + static_cast<uint64_t>(fake->calls - calls);
    fake->consumed_at(r.fence, done);
    TW_CHECK(fake->calls - calls <= 1);
    fake->open_gate();
    tw::bench::wait_fence(gpu.device.Get(), r.fence, done);
    tw_tween t = {};
    t.size = sizeof(t);
    const tw_status status = tw_take(session, 0, &t);
    got += status == TW_OK ? 'T' : t.reason == TW_REASON_ENGINE ? 'h' : '-';
    if (status == TW_OK) TW_CHECK(tw_give_back(session, &t, nullptr, 0) == TW_OK);
  }
  std::printf("%s\n%s\n", script.c_str(), got.c_str());
  // First; then A alone, a copy of A, tweens; cut and one hold; gap and one hold.
  TW_CHECK(got == "-hhTTT-hT-hTT");
  TW_CHECK(tw_close(session) == TW_OK);
  TW_CHECK(fake->flags.total() == 0 && !fake->alive);
  for (UINT64 i = 0; messages != nullptr && i < messages->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    messages->GetMessage(i, nullptr, &size);
    std::vector<uint64_t> storage(size / sizeof(uint64_t) + 1);
    auto* m = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
    must(messages->GetMessage(i, m, &size), "GetMessage");
    if (m->Severity > D3D12_MESSAGE_SEVERITY_ERROR) continue;
    std::fprintf(stderr, "debug layer: %s\n", m->pDescription);
    TW_CHECK(!"an error of the debug layer");
  }
}

// The engine by itself, with a caller that breaks the rules of the session.
void test_direct() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  const tw_setup setup = make_setup(gpu);
  ComPtr<ID3D12Fence> fence;
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
  for (int kind = 0; kind < 4; ++kind) {
    const auto fake = std::make_shared<Fake>(gpu, 1);
    std::unique_ptr<tw::Engine> engine;
    must(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine), "engine", setup.device);
    tw::ExternalPair pair;
    pair.a = pictures.of(1);
    pair.b = pictures.of(2);
    pair.fence = fence.Get();
    tw::ExternalResult first, second;
    TW_CHECK(engine->external()->process(pair, first) && first.submitted && first.texture == nullptr);
    TW_CHECK(first.waits[0].fence != nullptr && first.waits[1].fence != nullptr);
    if (kind == 0) {  // the GPU has not ended the first: no second submit
      TW_CHECK(engine->external()->process(pair, second) && !second.submitted && fake->calls == 1);
    }
    if (kind == 1) {  // it has, but the session has not ended its copy
      fake->open_gate();
      fake->drain();
      pair.previous = 1;
      TW_CHECK(engine->external()->process(pair, second) && !second.submitted && fake->calls == 1);
      must(fence->Signal(1), "Signal");
      TW_CHECK(engine->external()->process(pair, second) && second.submitted && fake->calls == 2);
    }
    if (kind == 2) {  // destroyed with work in flight: leaked
      engine.reset();
      TW_CHECK(fake->alive && !fake->terminated);
    }
    if (kind == 3) {
      fake->open_gate();
      fake->drain();
      engine.reset();
      TW_CHECK(!fake->alive && fake->terminated);
    }
    fake->open_gate();
    fake->drain();
    engine.reset();
    TW_CHECK(fake->alive == (kind == 2));
    TW_CHECK(fake->flags.total() == 0);
    if (fake->flags.total() != 0) fake->flags.print("direct");
  }
}

// The second submit reads the first input again as history, and that work ends last.
void test_late() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  const tw_setup setup = make_setup(gpu);
  ComPtr<ID3D12Fence> fence;
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
  for (int kind = 0; kind < 4; ++kind) {
    const bool unsaid = kind >= 2;  // the session is not told, and the engine finds out later
    const auto fake = std::make_shared<Fake>(gpu, 1);
    fake->late_history = true;
    if (unsaid) fake->raised = Fake::Raised::inputs_late;
    std::unique_ptr<tw::Engine> engine;
    must(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine), "engine", setup.device);
    tw::ExternalPair pair;
    pair.a = pictures.of(1);
    pair.b = pictures.of(2);
    pair.fence = fence.Get();
    tw::ExternalResult r;
    for (int i = 1; i <= 2; ++i) {
      r = {};
      TW_CHECK(engine->external()->process(pair, r) && r.submitted && fake->calls == i);
      fake->open_gate(false);
      fake->drain();
    }
    TW_CHECK(fake->lated == 1 && fake->pending());
    // The session waits for it as well.
    int open = 0;
    for (const auto& wait : r.waits) {
      open += wait.fence != nullptr && wait.fence->GetCompletedValue() < wait.value ? 1 : 0;
    }
    TW_CHECK(open == (unsaid ? 0 : 1));
    if (kind % 2 == 0) {
      TW_CHECK(engine->external()->process(pair, r) && fake->calls == 2);
      fake->settle();
      for (const auto& wait : r.waits) {
        if (wait.fence != nullptr) tw::bench::wait_fence(gpu.device.Get(), wait.fence, wait.value);
      }
      TW_CHECK(engine->external()->process(pair, r) && fake->calls == 3);
      fake->settle();
      for (const auto& wait : r.waits) {
        if (wait.fence != nullptr) tw::bench::wait_fence(gpu.device.Get(), wait.fence, wait.value);
      }
    }
    engine.reset();
    TW_CHECK(fake->alive == (kind % 2 == 1));  // in flight: leaked
    fake->open_gate();
    TW_CHECK(fake->flags.total() == 0);
  }
}

// The session has a reference to the texture of the last tween: until the engine ends, not longer (the
// fake flags that), and not shorter when tw_close does not free anything.
void test_texture() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  const tw_setup setup = make_setup(gpu);
  for (const bool shut : {false, true}) {
    const auto fake = std::make_shared<Fake>(gpu, 1);
    std::unique_ptr<tw::Engine> engine;
    must(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine), "engine", setup.device);
    tw_session* session = nullptr;
    must(tw::open_session(&setup, std::move(engine), &session), "session", setup.device);
    for (uint64_t i = 0; i < 4; ++i) {
      tw_picture p = {};
      p.size = sizeof(p);
      p.id = i;
      p.texture = pictures.of(i);
      p.ready_fence = gpu.fence.Get();
      p.time_ns = static_cast<int64_t>(i + 1) * kInterval;
      tw_release r = {};
      r.size = sizeof(r);
      TW_CHECK(tw_feed(session, &p, &r) == TW_OK);
      const uint64_t value = r.value + (i > 0 ? 1 : 0);
      fake->consumed_at(r.fence, value);
      if (i == 3 && shut) break;
      fake->open_gate();
      tw::bench::wait_fence(gpu.device.Get(), r.fence, value);
    }
    TW_CHECK(fake->produced != nullptr && fake->references(*fake->produced) == 1);
    TW_CHECK(tw_close(session) == (shut ? TW_TIMEOUT : TW_OK));
    TW_CHECK(fake->references(*fake->produced) == (shut ? 1u : 0u) && fake->alive == shut);
    fake->open_gate();
    fake->drain();
    TW_CHECK(fake->flags.total() == 0);
  }
}

// A component that says EOF after every reinit: a few tries, then holds. Nothing loops.
void test_eof() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  const tw_setup setup = make_setup(gpu);
  ComPtr<ID3D12Fence> fence;
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
  const auto fake = std::make_shared<Fake>(gpu, 1);
  fake->always_eof = true;
  std::unique_ptr<tw::Engine> engine;
  must(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine), "engine", setup.device);
  for (int i = 0; i < 12; ++i) {
    tw::ExternalPair pair;
    pair.a = pictures.of(1);
    pair.b = pictures.of(2);
    pair.fence = fence.Get();
    tw::ExternalResult r;
    TW_CHECK(engine->external()->process(pair, r) && r.texture == nullptr);
    if (r.waits[0].fence != nullptr) {
      tw::bench::wait_fence(gpu.device.Get(), r.waits[0].fence, r.waits[0].value);
    }
    fake->open_gate();
    fake->drain();
    if (i < 3) continue;
    TW_CHECK(i == 3 || !r.submitted);
  }
  TW_CHECK(fake->reinits == 3);
  engine.reset();
  TW_CHECK(fake->flags.total() == 0);

  // Not while the copy into the refused input still waits for the session.
  const auto other = std::make_shared<Fake>(gpu, 1);
  other->always_eof = true;
  must(tw::make_frc_engine(setup, std::make_unique<Component>(other), engine), "engine", setup.device);
  tw::ExternalPair pair;
  pair.a = pictures.of(1);
  pair.b = pictures.of(2);
  pair.fence = fence.Get();
  pair.value = 1;
  tw::ExternalResult r;
  TW_CHECK(engine->external()->process(pair, r) && r.submitted && other->calls == 1);
  TW_CHECK(engine->external()->process(pair, r) && other->calls == 1 && other->reinits == 0);
  must(fence->Signal(1), "Signal");
  tw::bench::wait_fence(gpu.device.Get(), r.waits[0].fence, r.waits[0].value);
  TW_CHECK(engine->external()->process(pair, r) && other->calls == 2 && other->reinits == 1);
  tw::bench::wait_fence(gpu.device.Get(), r.waits[0].fence, r.waits[0].value);
  engine.reset();
  TW_CHECK(other->flags.total() == 0 && !other->alive);
  TW_CHECK(fake->flags.total() == 0);
}

// The device is removed with a pair waiting, and the component then fails. WARP only, like those after it,
// each one in a process of its own: what is leaked keeps the removed device.
void test_lost() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  const auto fake = std::make_shared<Fake>(gpu, 1);
  const tw_setup setup = make_setup(gpu);
  std::unique_ptr<tw::Engine> engine;
  must(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine), "engine", setup.device);
  tw_session* session = nullptr;
  must(tw::open_session(&setup, std::move(engine), &session), "session", setup.device);
  tw_picture p = {};
  p.size = sizeof(p);
  p.ready_fence = gpu.fence.Get();
  tw_release r = {};
  r.size = sizeof(r);
  for (uint64_t i = 0; i < 2; ++i) {
    p.texture = pictures.of(i);
    p.id = i;
    p.time_ns += kInterval;
    TW_CHECK(tw_feed(session, &p, &r) == TW_OK);
  }
  fake->consumed_at(r.fence, r.value + 1);
  TW_CHECK(fake->calls == 1 && fake->done->GetCompletedValue() < fake->done_value);
  ComPtr<ID3D12Device5> device5;
  must(gpu.device.As(&device5), "ID3D12Device5");
  device5->RemoveDevice();
  TW_CHECK(FAILED(gpu.device->GetDeviceRemovedReason()));
  fake->lost = true;
  p.time_ns += kInterval;
  TW_CHECK(tw_feed(session, &p, &r) == TW_DEVICE_LOST && fake->calls == 1);
  TW_CHECK(tw_close(session) == TW_OK);
  // Leaked, and nothing of the component was called.
  TW_CHECK(fake->flags.total() == 0 && fake->alive && !fake->terminated && fake->reinits == 0);
}

void remove(Gpu& gpu) {
  ComPtr<ID3D12Device5> device5;
  must(gpu.device.As(&device5), "ID3D12Device5");
  device5->RemoveDevice();
  TW_CHECK(FAILED(gpu.device->GetDeviceRemovedReason()));
}

// Removed between two pairs, with the GPU idle and a reinit due: neither that, nor a submit, nor a release.
void test_lost_idle() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  const auto fake = std::make_shared<Fake>(gpu, 1);
  const tw_setup setup = make_setup(gpu);
  std::unique_ptr<tw::Engine> engine;
  must(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine), "engine", setup.device);
  tw::ExternalPair pair;
  pair.a = pictures.of(1);
  pair.b = pictures.of(2);
  pair.fence = gpu.fence.Get();
  tw::ExternalResult r;
  TW_CHECK(engine->external()->process(pair, r) && fake->calls == 1);
  fake->settle();
  fake->always_eof = true;
  TW_CHECK(engine->external()->process(pair, r) && fake->calls == 2);
  fake->settle();
  remove(gpu);
  r = {};
  TW_CHECK(!engine->external()->process(pair, r) && !r.submitted);
  TW_CHECK(fake->calls == 2 && fake->reinits == 0);
  engine.reset();
  TW_CHECK(fake->alive && !fake->terminated && fake->flags.total() == 0);
}

// Removed after the last pair, with the GPU idle: only the destructor sees it.
void test_lost_end() {
  Gpu gpu(true);
  const Pictures pictures(gpu);
  const auto fake = std::make_shared<Fake>(gpu, 1);
  const tw_setup setup = make_setup(gpu);
  std::unique_ptr<tw::Engine> engine;
  must(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine), "engine", setup.device);
  tw::ExternalPair pair;
  pair.a = pictures.of(1);
  pair.b = pictures.of(2);
  pair.fence = gpu.fence.Get();
  tw::ExternalResult r;
  TW_CHECK(engine->external()->process(pair, r) && fake->calls == 1);
  fake->settle();
  remove(gpu);
  engine.reset();
  TW_CHECK(fake->alive && !fake->terminated && fake->flags.total() == 0);
}

// Removed while the component is created.
void test_lost_create() {
  Gpu gpu(true);
  const auto fake = std::make_shared<Fake>(gpu, 1);
  fake->remove_in_create = true;
  std::unique_ptr<tw::Engine> engine;
  const tw_setup setup = make_setup(gpu);
  TW_CHECK(tw::make_frc_engine(setup, std::make_unique<Component>(fake), engine) == TW_DEVICE_LOST);
  TW_CHECK(engine == nullptr && fake->alive && !fake->terminated);
}

// What the trace says, of a component whose answers are known.
void test_trace() {
  using Call = tw::FrcTraceEvent::Call;
  Gpu gpu(true);
  const Pictures pictures(gpu);
  const tw_setup setup = make_setup(gpu);
  {  // null costs nothing: there is nothing around the component
    const auto fake = std::make_shared<Fake>(gpu, 1);
    std::unique_ptr<tw::FrcComponent> component = std::make_unique<Component>(fake);
    const tw::FrcComponent* self = component.get();
    component = tw::trace_frc(std::move(component), nullptr);
    TW_CHECK(component.get() == self);
  }
  for (const auto raised : {Fake::Raised::at_once, Fake::Raised::in_query}) {
    const auto fake = std::make_shared<Fake>(gpu, 1);
    fake->raised = raised;
    fake->holds = 1;
    std::vector<tw::FrcTraceEvent> events;
    std::unique_ptr<tw::Engine> engine;
    must(tw::make_frc_engine(setup,
                             tw::trace_frc(std::make_unique<Component>(fake),
                                           [&](const tw::FrcTraceEvent& e) { events.push_back(e); }),
                             engine),
         "engine", setup.device);
    tw::ExternalPair pair;
    pair.a = pictures.of(1);
    pair.b = pictures.of(2);
    pair.fence = gpu.fence.Get();
    for (int i = 0; i < 3; ++i) {
      tw::ExternalResult r;
      TW_CHECK(engine->external()->process(pair, r) && fake->calls == i + 1);
      fake->settle();
    }
    const bool at_once = raised == Fake::Raised::at_once;
    int submits = 0, queries = 0;
    std::string held;
    for (size_t i = 0; i < events.size(); ++i) {
      const tw::FrcTraceEvent& e = events[i];
      if (e.call == Call::references) {
        TW_CHECK(e.texture != nullptr);
        held += std::to_string(e.references);
        continue;
      }
      TW_CHECK(e.status == FrcStatus::ok && e.ns >= 0 && e.ns < 1'000'000'000);
      TW_CHECK(e.before.texture != nullptr && e.before.fence != nullptr);
      TW_CHECK(e.after.texture == e.before.texture && e.after.fence == e.before.fence);
      if (e.call == Call::submit) {
        ++submits;
        TW_CHECK(e.before.state == D3D12_RESOURCE_STATE_COMMON);
        TW_CHECK(e.after.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        TW_CHECK(e.after.value == e.before.value + (at_once ? 1 : 0));
        TW_CHECK(e.output.texture == nullptr);
        TW_CHECK(e.after.completed < e.before.value + 1);  // the gate is shut
      } else {
        ++queries;
        TW_CHECK(events[i - 1].call == Call::submit && e.before.value == events[i - 1].after.value);
        TW_CHECK(e.after.value == e.before.value + (at_once ? 0 : 1));
        TW_CHECK(e.output.texture == fake->produced->texture.Get() || queries < 3);
        TW_CHECK(e.output.fence != nullptr && e.output.value > 0);
        TW_CHECK(e.output.fence != e.after.fence && e.output_flags == D3D12_RESOURCE_FLAG_NONE);
      }
    }
    // Asked about an input when there was an output after it: the first one, before the third pair.
    TW_CHECK(submits == 3 && queries == 3 && held == "1");
    engine.reset();
    TW_CHECK(!fake->alive && fake->terminated && fake->flags.total() == 0);
  }
}

// A call that waits for the gate on the CPU is let go, and known. One that does not is left alone.
void test_rescue() {
  Gpu gpu(true);
  ComPtr<ID3D12Fence> gate;
  must(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "fence");
  {
    tw::GateRescue rescue(gate.Get(), 1, 2000);
    TW_CHECK(!rescue.fired() && !rescue.fired());
  }
  TW_CHECK(gate->GetCompletedValue() == 0);
  tw::GateRescue rescue(gate.Get(), 2, 100);
  tw::bench::wait_fence(gpu.device.Get(), gate.Get(), 2);
  TW_CHECK(rescue.fired() && gate->GetCompletedValue() == 2);
}

// The waits of upload and download call the beat, and need none.
void test_beat() {
  Gpu gpu(true);
  constexpr uint32_t kSide = 2048;
  const ComPtr<ID3D12Resource> texture = gpu.make_texture(kSide, kSide, TW_FORMAT_RGBA8);
  std::vector<uint8_t> bytes(kSide * kSide * 4, 7);
  gpu.upload(texture.Get(), bytes.data());
  int beats = 0;
  gpu.beat = [&] { ++beats; };
  for (int i = 0; i < 20 && beats == 0; ++i) gpu.upload(texture.Get(), bytes.data());
  TW_CHECK(beats > 0);
  beats = 0;
  for (int i = 0; i < 20 && beats == 0; ++i) gpu.download(texture.Get(), bytes.data());
  TW_CHECK(beats > 0);
}

struct Case {
  std::string_view name;
  void (*run)();
};
constexpr Case kCases[] = {{"model", test_model},   {"table", test_table}, {"direct", test_direct},
                           {"eof", test_eof},     {"lost", test_lost},   {"late", test_late},
                           {"texture", test_texture}, {"unkind", test_unkind}, {"trace", test_trace},
                           {"rescue", test_rescue}, {"beat", test_beat},
                           {"lost_idle", test_lost_idle}, {"lost_end", test_lost_end},
                           {"lost_create", test_lost_create}};

DWORD WINAPI watchdog(void*) {
  Sleep(55000);
  std::fputs("the test took too long\n", stderr);
  TerminateProcess(GetCurrentProcess(), 9);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  CloseHandle(CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr));
  for (const Case& c : kCases) {
    if (argc != 2 || c.name != argv[1]) continue;
    try {
      c.run();
    } catch (const std::exception& e) {
      std::fprintf(stderr, "%s\n", e.what());
      TW_CHECK(!"the test could not go on");
    }
    std::fflush(nullptr);
    // Not a plain return: objects were leaked on purpose.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(TW_CHECK_RESULT()));
  }
  std::fputs("unknown case\n", stderr);
  return 2;
}