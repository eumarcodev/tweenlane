// The session on a Direct3D 12 device. Usage: core_gpu_test <case> [--adapter hardware]
// Without the option it runs on WARP. The hardware run, and the "pace" case, go under tw-guard.

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "core/copy.h"
#include "core/session.h"
#include "gpu_gate.h"
#include "win_process.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kInterval = 33 * kMs;
constexpr int64_t kDelay = 100 * kMs;
constexpr DWORD kWaitMs = 10000;
constexpr DWORD kBlockedMs = 200;    // how long a blocked fence is watched
constexpr double kCallBoundMs = 500;  // generous: WARP, the debug layer and a busy CI machine

bool g_hardware = false;

double now_ms() {
  LARGE_INTEGER ticks, frequency;
  QueryPerformanceCounter(&ticks);
  QueryPerformanceFrequency(&frequency);
  return 1000.0 * static_cast<double>(ticks.QuadPart) / static_cast<double>(frequency.QuadPart);
}

// Tells tw-guard, if there is one, that the test is alive.
void beat() {
  static const HANDLE event = [] {
    wchar_t name[128] = {};
    const DWORD size = GetEnvironmentVariableW(L"TW_GUARD_HEARTBEAT", name, 128);
    return size > 0 && size < 128 ? OpenEventW(EVENT_MODIFY_STATE, FALSE, name) : nullptr;
  }();
  if (event != nullptr) SetEvent(event);
}

// Whatever happens, the process ends.
DWORD WINAPI watchdog(void*) {
  Sleep(55000);
  std::fputs("the test took too long\n", stderr);
  TerminateProcess(GetCurrentProcess(), 9);
  return 0;
}

// The setup of the test itself went wrong; nothing more can be checked.
void must(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    char text[128];
    std::snprintf(text, sizeof(text), "%s: 0x%08lx", what, static_cast<unsigned long>(hr));
    throw std::runtime_error(text);
  }
}

bool wait(ID3D12Fence* fence, uint64_t value, DWORD ms = kWaitMs) {
  if (fence->GetCompletedValue() >= value) return true;
  const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  must(fence->SetEventOnCompletion(value, event), "SetEventOnCompletion");
  const bool done = WaitForSingleObject(event, ms) == WAIT_OBJECT_0;
  if (done) CloseHandle(event);  // otherwise the fence may still use it
  return done;
}

D3D12_RESOURCE_BARRIER barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                               D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  return b;
}

// What picture number `id` contains, byte by byte, the planes one after the other. Never 0.
uint8_t pattern(uint64_t id, uint32_t plane, uint32_t x, uint32_t y) {
  const uint64_t n = (id + 1) * 0x9E3779B97F4A7C15ull + plane * 0x632BE5ABull + x * 31ull + y * 17ull;
  return static_cast<uint8_t>(1 + (n ^ n >> 29 ^ (static_cast<uint64_t>(x) * y)) % 255);
}

// The host's side: a device, a direct queue, textures written and read through the CPU.
class Host {
 public:
  explicit Host(bool debug = true) {
    if (debug) {
      ComPtr<ID3D12Debug1> layer;
      if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)))) {
        layer->EnableDebugLayer();
        layer->SetEnableGPUBasedValidation(TRUE);
      } else {
        std::puts("the D3D12 debug layer is not available");
      }
    }
    ComPtr<IDXGIFactory6> factory;
    must(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
    if (g_hardware && !tw::gpu_allowed()) throw std::runtime_error("no GPU allowed");
    if (g_hardware) {
      must(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                               IID_PPV_ARGS(&adapter)),
           "EnumAdapterByGpuPreference");
    } else {
      must(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)), "EnumWarpAdapter");
    }
    DXGI_ADAPTER_DESC1 desc = {};
    adapter->GetDesc1(&desc);
    if (((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) == g_hardware) {
      throw std::runtime_error("wrong kind of adapter");
    }
    std::printf("adapter: %ls\n", desc.Description);
    must(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)),
         "D3D12CreateDevice");
    if (debug && SUCCEEDED(device.As(&messages_))) {
      std::puts("the D3D12 debug layer and GPU-based validation are on");
    }
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    must(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
    fence = make_fence();
  }

  ~Host() { wait(fence.Get(), value); }

  ComPtr<ID3D12Fence> make_fence() {
    ComPtr<ID3D12Fence> out;
    must(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&out)), "CreateFence");
    return out;
  }

  ComPtr<ID3D12Resource> make_texture(uint32_t width, uint32_t height, DXGI_FORMAT format,
                                      uint16_t mips = 1) {
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = mips;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ComPtr<ID3D12Resource> out;
    must(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                         D3D12_RESOURCE_STATE_COMMON, nullptr,
                                         IID_PPV_ARGS(&out)),
         "CreateCommittedResource");
    return out;
  }

  // Puts picture `id` in the texture, on the GPU, after `after` reaches `after_value` (if given).
  // Returns the value of `fence` that says it is done.
  uint64_t write(ID3D12Resource* texture, uint64_t id, ID3D12Fence* after = nullptr,
                 uint64_t after_value = 0) {
    const Layout layout(device.Get(), texture);
    ComPtr<ID3D12Resource> buffer = make_buffer(layout.total, D3D12_HEAP_TYPE_UPLOAD);
    uint8_t* bytes = nullptr;
    must(buffer->Map(0, nullptr, reinterpret_cast<void**>(&bytes)), "Map");
    layout.each_row([&](uint32_t plane, uint32_t y, uint64_t offset, uint32_t row) {
      for (uint32_t x = 0; x < row; ++x) bytes[offset + x] = pattern(id, plane, x, y);
    });
    buffer->Unmap(0, nullptr);
    return copy(texture, buffer.Get(), layout, true, after, after_value);
  }

  // True if the texture holds picture `id`.
  bool holds(ID3D12Resource* texture, uint64_t id) {
    const Layout layout(device.Get(), texture);
    ComPtr<ID3D12Resource> buffer = make_buffer(layout.total, D3D12_HEAP_TYPE_READBACK);
    const uint64_t done = copy(texture, buffer.Get(), layout, false, nullptr, 0);
    if (!wait(fence.Get(), done)) return false;
    uint8_t* bytes = nullptr;
    must(buffer->Map(0, nullptr, reinterpret_cast<void**>(&bytes)), "Map");
    bool same = true;
    layout.each_row([&](uint32_t plane, uint32_t y, uint64_t offset, uint32_t row) {
      for (uint32_t x = 0; x < row; ++x) same = same && bytes[offset + x] == pattern(id, plane, x, y);
    });
    buffer->Unmap(0, nullptr);
    return same;
  }

  // Errors and corruption reported by the debug layer.
  int errors() {
    int count = 0;
    if (messages_ == nullptr) return 0;
    for (UINT64 i = 0; i < messages_->GetNumStoredMessages(); ++i) {
      SIZE_T size = 0;
      messages_->GetMessage(i, nullptr, &size);
      std::vector<uint64_t> storage(size / sizeof(uint64_t) + 1);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
      if (FAILED(messages_->GetMessage(i, message, &size))) continue;
      if (message->Severity != D3D12_MESSAGE_SEVERITY_ERROR &&
          message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION) {
        continue;
      }
      ++count;
      std::fprintf(stderr, "debug layer: %s\n", message->pDescription);
    }
    messages_->ClearStoredMessages();
    return count;
  }

  bool debug_layer() const { return messages_ != nullptr; }

  ComPtr<IDXGIAdapter3> adapter;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;

 private:
  struct Layout {
    Layout(ID3D12Device* device, ID3D12Resource* texture) {
      const D3D12_RESOURCE_DESC desc = texture->GetDesc();
      planes = desc.Format == DXGI_FORMAT_NV12 ? 2u : 1u;
      device->GetCopyableFootprints(&desc, 0, planes, 0, footprints, rows, row_bytes, &total);
    }
    template <typename F>
    void each_row(F&& f) const {
      for (uint32_t plane = 0; plane < planes; ++plane) {
        for (uint32_t y = 0; y < rows[plane]; ++y) {
          f(plane, y,
            footprints[plane].Offset + static_cast<uint64_t>(y) * footprints[plane].Footprint.RowPitch,
            static_cast<uint32_t>(row_bytes[plane]));
        }
      }
    }
    uint32_t planes = 1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[2] = {};
    UINT rows[2] = {};
    UINT64 row_bytes[2] = {};
    UINT64 total = 0;
  };

  ComPtr<ID3D12Resource> make_buffer(uint64_t size, D3D12_HEAP_TYPE type) {
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = type;
    ComPtr<ID3D12Resource> out;
    must(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                         type == D3D12_HEAP_TYPE_UPLOAD
                                             ? D3D12_RESOURCE_STATE_GENERIC_READ
                                             : D3D12_RESOURCE_STATE_COPY_DEST,
                                         nullptr, IID_PPV_ARGS(&out)),
         "CreateCommittedResource (buffer)");
    return out;
  }

  uint64_t copy(ID3D12Resource* texture, ID3D12Resource* buffer, const Layout& layout,
                bool to_texture, ID3D12Fence* after, uint64_t after_value) {
    std::erase_if(busy_, [&](const Busy& b) { return b.value <= fence->GetCompletedValue(); });
    Busy b;
    b.buffer = buffer;
    b.texture = texture;
    must(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&b.allocator)),
         "CreateCommandAllocator");
    must(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, b.allocator.Get(), nullptr,
                                   IID_PPV_ARGS(&b.list)),
         "CreateCommandList");
    const D3D12_RESOURCE_STATES state =
        to_texture ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE;
    D3D12_RESOURCE_BARRIER to = barrier(texture, D3D12_RESOURCE_STATE_COMMON, state);
    b.list->ResourceBarrier(1, &to);
    for (uint32_t plane = 0; plane < layout.planes; ++plane) {
      D3D12_TEXTURE_COPY_LOCATION tex = {};
      tex.pResource = texture;
      tex.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      tex.SubresourceIndex = plane;
      D3D12_TEXTURE_COPY_LOCATION buf = {};
      buf.pResource = buffer;
      buf.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      buf.PlacedFootprint = layout.footprints[plane];
      b.list->CopyTextureRegion(to_texture ? &tex : &buf, 0, 0, 0, to_texture ? &buf : &tex,
                                nullptr);
    }
    D3D12_RESOURCE_BARRIER back = barrier(texture, state, D3D12_RESOURCE_STATE_COMMON);
    b.list->ResourceBarrier(1, &back);
    must(b.list->Close(), "Close");
    if (after != nullptr) must(queue->Wait(after, after_value), "Wait");
    ID3D12CommandList* lists[] = {b.list.Get()};
    queue->ExecuteCommandLists(1, lists);
    must(queue->Signal(fence.Get(), ++value), "Signal");
    b.value = value;
    busy_.push_back(std::move(b));
    return value;
  }

  struct Busy {
    ComPtr<ID3D12Resource> buffer, texture;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    uint64_t value = 0;
  };
  std::vector<Busy> busy_;
  ComPtr<ID3D12InfoQueue> messages_;
};

// The injected engine: the "tween" is a copy of A or of B.
struct Control {
  bool copy_b = false;
  bool hold = false;
  bool fail = false;
  int alive = 0;  // engines not destroyed yet
};

class CopyEngine : public tw::Engine {
 public:
  explicit CopyEngine(Control& control) : control_(control) { ++control_.alive; }
  ~CopyEngine() override { --control_.alive; }
  bool record(ID3D12GraphicsCommandList* list, ID3D12Resource* a, ID3D12Resource* b,
              ID3D12Resource* out) override {
    if (control_.fail) throw std::runtime_error("engine failure");
    ID3D12Resource* source = control_.copy_b ? b : a;
    D3D12_RESOURCE_BARRIER to[] = {
        barrier(source, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE),
        barrier(out, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)};
    list->ResourceBarrier(2, to);
    tw::record_copy(list, out, source);
    D3D12_RESOURCE_BARRIER back[] = {
        barrier(source, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON),
        barrier(out, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON)};
    list->ResourceBarrier(2, back);
    return !control_.hold;  // what was recorded must be thrown away
  }
  uint64_t vram_bytes() const override { return 12345; }

 private:
  Control& control_;
};

// An external engine, in the way FRC works: one texture for all its results, a queue of its own, and
// pictures left in another state. `gate` delays the result; `late` delays a second read of B.
struct ExternalControl {
  ComPtr<ID3D12Fence> gate, late;  // null: none
  uint64_t gate_value = 0, late_value = 0;
  bool copy_b = true;
  bool hold = false;     // with work that reads the pictures, but without a result
  bool refuse = false;   // hold, and nothing submitted
  bool fail = false;     // after the work was submitted
  bool fail_early = false;
  bool throws = false;
  int alive = 0;
  std::string calls;  // of process(): c contiguous, x not
  ComPtr<ID3D12Resource> second;  // what the second read got
};

class ExternalTestEngine : public tw::ExternalEngine {
 public:
  ExternalTestEngine(Host& host, ExternalControl& control) : device_(host.device), c_(control) {
    D3D12_COMMAND_QUEUE_DESC desc = {};
    desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    must(device_->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue_)), "CreateCommandQueue");
    for (ComPtr<ID3D12Fence>& f : fences_) f = host.make_fence();
    ++c_.alive;
  }
  ~ExternalTestEngine() override { --c_.alive; }

  bool process(const tw::ExternalPair& pair, tw::ExternalResult& result) override {
    c_.calls += pair.contiguous ? 'c' : 'x';
    if (c_.fail_early) return false;
    if (c_.refuse) return true;
    if (result_ == nullptr) {
      D3D12_RESOURCE_DESC desc = pair.a->GetDesc();
      D3D12_HEAP_PROPERTIES heap = {};
      heap.Type = D3D12_HEAP_TYPE_DEFAULT;
      const auto make = [&](D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource>& out) {
        must(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                              IID_PPV_ARGS(out.GetAddressOf())),
             "CreateCommittedResource");
      };
      make(kRead, result_);
      make(D3D12_RESOURCE_STATE_COMMON, c_.second);
    }
    must(queue_->Wait(pair.fence, pair.value), "Wait");
    if (c_.gate != nullptr) must(queue_->Wait(c_.gate.Get(), c_.gate_value), "Wait");
    ++value_;
    // Both pictures are left in kRead.
    run([&](ID3D12GraphicsCommandList* list) {
      D3D12_RESOURCE_BARRIER to[] = {
          barrier(pair.a, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE),
          barrier(pair.b, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE),
          barrier(result_.Get(), kRead, D3D12_RESOURCE_STATE_COPY_DEST)};
      list->ResourceBarrier(3, to);
      tw::record_copy(list, result_.Get(), c_.copy_b ? pair.b : pair.a);
      D3D12_RESOURCE_BARRIER back[] = {
          barrier(pair.a, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead),
          barrier(result_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kRead)};
      list->ResourceBarrier(2, back);
    });
    must(queue_->Signal(fences_[0].Get(), value_), "Signal");
    if (c_.late != nullptr) must(queue_->Wait(c_.late.Get(), c_.late_value), "Wait");
    run([&](ID3D12GraphicsCommandList* list) {
      D3D12_RESOURCE_BARRIER to =
          barrier(c_.second.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      list->ResourceBarrier(1, &to);
      tw::record_copy(list, c_.second.Get(), pair.b);
      D3D12_RESOURCE_BARRIER back[] = {
          barrier(pair.b, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead),
          barrier(c_.second.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON)};
      list->ResourceBarrier(2, back);
    });
    must(queue_->Signal(fences_[1].Get(), value_), "Signal");
    result.submitted = true;
    if (c_.throws) throw std::runtime_error("engine failure");
    if (c_.fail) return false;
    result.a_state = result.b_state = kRead;
    result.waits[0] = {fences_[1].Get(), value_};
    result.waits[2] = {fences_[0].Get(), value_};
    if (!c_.hold) {
      result.texture = result_.Get();
      result.texture_state = kRead;
    }
    return true;
  }

 private:
  static constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

  template <typename F>
  void run(F&& record) {
    lists_.emplace_back();
    allocators_.emplace_back();
    must(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                         IID_PPV_ARGS(&allocators_.back())),
         "CreateCommandAllocator");
    must(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocators_.back().Get(),
                                    nullptr, IID_PPV_ARGS(&lists_.back())),
         "CreateCommandList");
    record(lists_.back().Get());
    must(lists_.back()->Close(), "Close");
    ID3D12CommandList* lists[] = {lists_.back().Get()};
    queue_->ExecuteCommandLists(1, lists);
  }

  ComPtr<ID3D12Device> device_;
  ExternalControl& c_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fences_[2];
  uint64_t value_ = 0;
  ComPtr<ID3D12Resource> result_;
  std::vector<ComPtr<ID3D12CommandAllocator>> allocators_;
  std::vector<ComPtr<ID3D12GraphicsCommandList>> lists_;
};

tw_setup make_setup(Host& host, uint32_t format = TW_FORMAT_RGBA8, uint32_t width = 160,
                    uint32_t height = 90) {
  tw_setup s = {};
  s.size = sizeof(s);
  s.width = width;
  s.height = height;
  s.format = format;
  s.color = TW_COLOR_SDR_BT709;
  s.engine = TW_ENGINE_HOLD;
  s.device = host.device.Get();
  s.interval_ns = kInterval;
  s.delay_ns = kDelay;
  return s;
}

// A session plus what the host remembers about it. Picture n has the time n * interval.
struct Client {
  explicit Client(Host& h, uint32_t format = TW_FORMAT_RGBA8, uint32_t width = 160,
                  uint32_t height = 90)
      : host(h), setup(make_setup(h, format, width, height)) {
    const tw_status status =
        tw::open_session(&setup, std::make_unique<CopyEngine>(control), &session);
    if (status != TW_OK) throw std::runtime_error("open_session: " + std::to_string(status));
  }
  Client(Host& h, ExternalControl& external, uint32_t format = TW_FORMAT_RGBA8, uint32_t width = 160,
         uint32_t height = 90)
      : host(h), setup(make_setup(h, format, width, height)) {
    const tw_status status = tw::open_session(
        &setup, std::make_unique<ExternalTestEngine>(h, external), &session);
    if (status != TW_OK) throw std::runtime_error("open_session: " + std::to_string(status));
  }
  ~Client() {
    if (session != nullptr) TW_CHECK(close() == TW_OK);
  }

  ComPtr<ID3D12Resource> texture() {
    return host.make_texture(
        setup.width, setup.height,
        setup.format == TW_FORMAT_NV12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_R8G8B8A8_UNORM);
  }

  tw_status feed_raw(ID3D12Resource* tex, uint64_t id, ID3D12Fence* fence, uint64_t value,
                     uint32_t flags = 0) {
    tw_picture p = {};
    p.size = sizeof(p);
    p.flags = flags;
    p.texture = tex;
    p.ready_fence = fence;
    p.ready_value = value;
    p.time_ns = static_cast<int64_t>(id) * kInterval;
    p.id = id;
    release = {};
    release.size = sizeof(release);
    const double start = now_ms();
    const tw_status status = tw_feed(session, &p, &release);
    const double ms = now_ms() - start;
    TW_CHECK(ms < kCallBoundMs);
    return status;
  }

  // Writes picture `id` to a new texture and feeds it, without waiting for anything.
  tw_status feed(uint64_t id, uint32_t flags = 0) {
    ComPtr<ID3D12Resource> tex = texture();
    const uint64_t ready = host.write(tex.Get(), id);
    return feed_raw(tex.Get(), id, host.fence.Get(), ready, flags);
  }

  // Waits until the GPU did everything, on a fence the test keeps.
  bool drain(uint64_t extra = 0) { return wait(release.fence, release.value + extra); }

  tw_status take(int64_t now = 0) {
    tween = {};
    tween.size = sizeof(tween);
    const double start = now_ms();
    const tw_status status = tw_take(session, now, &tween);
    TW_CHECK(now_ms() - start < kCallBoundMs);
    return status;
  }
  bool take_hold(tw_reason reason, int64_t now = 0) {
    return take(now) == TW_HOLD && tween.reason == static_cast<uint32_t>(reason) &&
           tween.texture == nullptr;
  }
  // Feeds `id`, waits for the pair (one value after the copy) and takes the tween.
  bool tween_of(uint64_t id) {
    return feed(id) == TW_OK && drain(1) && take() == TW_OK && tween.b_id == id;
  }
  tw_status give(const tw_tween& t, ID3D12Fence* fence = nullptr, uint64_t value = 0) {
    return tw_give_back(session, &t, fence, value);
  }
  tw_stats stats() {
    tw_stats s = {};
    s.size = sizeof(s);
    TW_CHECK(tw_stats_read(session, &s) == TW_OK);
    return s;
  }
  tw_status close() {
    const tw_status status = tw_close(session);
    if (status != TW_OUTPUT_HELD) session = nullptr;
    return status;
  }

  Host& host;
  Control control;
  tw_setup setup;
  tw_session* session = nullptr;
  tw_release release = {};
  tw_tween tween = {};
};

void test_setup() {
  Host host;
  Control control;
  const tw_setup good = make_setup(host);
  tw_session* out = nullptr;
  const auto open = [&](const tw_setup* s) {
    out = reinterpret_cast<tw_session*>(1);
    const tw_status status = tw::open_session(s, std::make_unique<CopyEngine>(control), &out);
    TW_CHECK((status == TW_OK) == (out != nullptr));
    if (out != nullptr) TW_CHECK(tw_close(out) == TW_OK);
    return status;
  };
  TW_CHECK(open(&good) == TW_OK);
  TW_CHECK(open(nullptr) == TW_BAD_ARGUMENT);
  TW_CHECK(tw::open_session(&good, std::make_unique<CopyEngine>(control), nullptr) ==
           TW_BAD_ARGUMENT);
  TW_CHECK(tw_open(&good, nullptr) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_open(nullptr, &out) == TW_BAD_ARGUMENT);

  const auto with = [&](auto&& change) {
    tw_setup s = good;
    change(s);
    const tw_status status = open(&s);
    tw_session* none = nullptr;
    // The public function refuses the same setups. It has an engine for hold and blend only.
    const tw_status open_status = tw_open(&s, &none);
    TW_CHECK(open_status ==
             (status == TW_OK && s.engine > TW_ENGINE_BLEND ? TW_UNSUPPORTED : status));
    TW_CHECK((none != nullptr) == (open_status == TW_OK));
    if (none != nullptr) TW_CHECK(tw_close(none) == TW_OK);
    return status;
  };
  TW_CHECK(with([](tw_setup& s) { s.size = 0; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.size -= 1; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.size += 8; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.device = nullptr; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.width = 0; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.height = 0; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.width = 16385; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.height = UINT32_MAX; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.format = 0; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.format = 3; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.color = 0; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.color = 3; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.engine = 0; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.engine = 6; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.interval_ns = 0; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.delay_ns = -1; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.late_margin_ns = -1; }) == TW_BAD_ARGUMENT);
  TW_CHECK(with([](tw_setup& s) { s.color = TW_COLOR_HDR10; }) == TW_UNSUPPORTED);
  const auto nv12 = [](uint32_t width, uint32_t height) {
    return [=](tw_setup& s) {
      s.format = TW_FORMAT_NV12;
      s.width = width;
      s.height = height;
    };
  };
  TW_CHECK(with(nv12(161, 90)) == TW_BAD_ARGUMENT);
  TW_CHECK(with(nv12(160, 91)) == TW_BAD_ARGUMENT);
  TW_CHECK(with(nv12(160, 90)) == TW_OK);
  TW_CHECK(with([](tw_setup& s) { s.width = s.height = 91; }) == TW_OK);  // odd is fine in RGBA8
  // 7 textures of 1 GiB: refused before anything is allocated.
  TW_CHECK(with([](tw_setup& s) { s.width = s.height = 16384; }) == TW_NO_MEMORY);
  for (uint32_t e = TW_ENGINE_HOLD; e <= TW_ENGINE_NEURAL; ++e) {
    TW_CHECK(with([&](tw_setup& s) { s.engine = e; }) == TW_OK);
  }
  TW_CHECK(control.alive == 0);

  // Arguments of the other calls.
  Client c(host);
  tw_session* s = c.session;
  ComPtr<ID3D12Resource> tex = c.texture();
  tw_picture p = {};
  p.size = sizeof(p);
  p.texture = tex.Get();
  p.ready_fence = host.fence.Get();
  tw_release r = {};
  r.size = sizeof(r);
  tw_tween t = {};
  t.size = sizeof(t);
  tw_stats st = {};
  st.size = sizeof(st);
  TW_CHECK(tw_feed(nullptr, &p, &r) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_feed(s, nullptr, &r) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_feed(s, &p, nullptr) == TW_BAD_ARGUMENT);
  const auto feed_with = [&](auto&& change) {
    tw_picture bad = p;
    change(bad);
    return tw_feed(s, &bad, &r);
  };
  TW_CHECK(feed_with([](tw_picture& b) { b.size = 0; }) == TW_BAD_ARGUMENT);
  TW_CHECK(feed_with([](tw_picture& b) { b.texture = nullptr; }) == TW_BAD_ARGUMENT);
  TW_CHECK(feed_with([](tw_picture& b) { b.ready_fence = nullptr; }) == TW_BAD_ARGUMENT);
  TW_CHECK(feed_with([](tw_picture& b) { b.flags = 4; }) == TW_BAD_ARGUMENT);
  TW_CHECK(feed_with([](tw_picture& b) { b.flags = 3; }) == TW_BAD_ARGUMENT);
  const ComPtr<ID3D12Resource> wrong[] = {
      host.make_texture(161, 90, DXGI_FORMAT_R8G8B8A8_UNORM),
      host.make_texture(160, 91, DXGI_FORMAT_R8G8B8A8_UNORM),
      host.make_texture(160, 90, DXGI_FORMAT_B8G8R8A8_UNORM),
      host.make_texture(160, 90, DXGI_FORMAT_NV12),
      host.make_texture(160, 90, DXGI_FORMAT_R8G8B8A8_UNORM, 2)};
  for (const ComPtr<ID3D12Resource>& w : wrong) {
    TW_CHECK(feed_with([&](tw_picture& b) { b.texture = w.Get(); }) == TW_BAD_ARGUMENT);
  }
  r.size = 1;
  TW_CHECK(tw_feed(s, &p, &r) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_take(nullptr, 0, &t) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_take(s, 0, nullptr) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_take(s, 0, &t) == TW_EMPTY);  // none of the refused pictures left a result
  TW_CHECK(tw_give_back(nullptr, &t, nullptr, 0) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_give_back(s, nullptr, nullptr, 0) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_give_back(s, &t, nullptr, 0) == TW_BAD_ARGUMENT);
  t.size = 0;
  TW_CHECK(tw_take(s, 0, &t) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_give_back(s, &t, nullptr, 0) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_stats_read(nullptr, &st) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_stats_read(s, nullptr) == TW_BAD_ARGUMENT);
  st.size = 1;
  TW_CHECK(tw_stats_read(s, &st) == TW_BAD_ARGUMENT);
  TW_CHECK(tw_close(nullptr) == TW_BAD_ARGUMENT);
  TW_CHECK(c.stats().accepted == 0 && c.stats().vram_bytes > 0);
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

void test_content(uint32_t format) {
  Host host;
  Client c(host, format);
  TW_CHECK(c.feed(0) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  for (uint64_t id = 1; id <= 12; ++id) {
    c.control.copy_b = id % 2 == 0;
    TW_CHECK(c.tween_of(id));
    TW_CHECK(c.tween.a_id == id - 1);
    TW_CHECK(c.tween.target_ns ==
             static_cast<int64_t>(id) * kInterval - kInterval / 2 + kDelay);
    TW_CHECK(c.tween.ready_fence->GetCompletedValue() >= c.tween.ready_value);
    TW_CHECK(c.tween.texture != nullptr);
    if (c.tween.texture == nullptr) return;
    const uint64_t source = c.control.copy_b ? id : id - 1;
    TW_CHECK(host.holds(c.tween.texture, source));
    TW_CHECK(!host.holds(c.tween.texture, source + 1));  // the check can fail
    TW_CHECK(c.give(c.tween) == TW_OK);
  }
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

// The host's write is stuck behind a gate, and the picture is fed before it happened.
void test_late_fence() {
  Host host;
  Client c(host);
  const ComPtr<ID3D12Fence> gate = host.make_fence();
  TW_CHECK(c.feed(0) == TW_OK);
  TW_CHECK(c.drain());
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  c.control.copy_b = true;

  ComPtr<ID3D12Resource> tex = c.texture();
  TW_CHECK(wait(host.fence.Get(), host.write(tex.Get(), 100)));  // the wrong content
  const uint64_t ready = host.write(tex.Get(), 1, gate.Get(), 1);
  TW_CHECK(c.feed_raw(tex.Get(), 1, host.fence.Get(), ready) == TW_OK);
  // Neither the copy (release) nor the pair may go on.
  TW_CHECK(!wait(c.release.fence, c.release.value, kBlockedMs));
  TW_CHECK(c.take() == TW_NOT_READY);
  TW_CHECK(host.fence->GetCompletedValue() < ready);
  must(gate->Signal(1), "Signal");
  TW_CHECK(c.drain(1));
  TW_CHECK(c.take() == TW_OK);
  TW_CHECK(c.tween.texture != nullptr && host.holds(c.tween.texture, 1));
  TW_CHECK(c.give(c.tween) == TW_OK);
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

// The host overwrites each input as soon as the release fence allows it. The overwrite is queued
// beforehand, so it starts right at the signal. Large pictures, to give an early one a chance.
void test_release_fence() {
  Host host;
  Client c(host, TW_FORMAT_RGBA8, 1024, 1024);
  ComPtr<ID3D12Resource> tex = c.texture();
  c.control.copy_b = true;
  for (uint64_t id = 0; id < 12; ++id) {
    beat();
    const ComPtr<ID3D12Fence> gate = host.make_fence();
    const uint64_t ready = host.write(tex.Get(), id);
    TW_CHECK(wait(host.fence.Get(), ready));
    TW_CHECK(c.feed_raw(tex.Get(), id, gate.Get(), 1) == TW_OK);
    const uint64_t overwritten = host.write(tex.Get(), id + 1000, c.release.fence, c.release.value);
    must(gate->Signal(1), "Signal");
    TW_CHECK(wait(host.fence.Get(), overwritten));
    if (id == 0) {
      TW_CHECK(c.take_hold(TW_REASON_FIRST));
      continue;
    }
    TW_CHECK(c.drain(1));
    TW_CHECK(c.take() == TW_OK);
    TW_CHECK(c.tween.texture != nullptr && host.holds(c.tween.texture, id));
    TW_CHECK(c.give(c.tween) == TW_OK);
  }
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

// The timestamps of every pair are its own: ordered after the ones before, whatever is waiting.
void test_gpu_time() {
  TW_CHECK(tw::ticks_to_ns(5, 5, 100) == 0);
  TW_CHECK(tw::ticks_to_ns(5, 4, 100) == 0 && tw::ticks_to_ns(0, 9, 0) == 0);
  TW_CHECK(tw::ticks_to_ns(10, 13, 100'000'000) == 30);
  TW_CHECK(tw::ticks_to_ns(0, 1'000'000'000'000, 100'000'000) == 10'000'000'000'000);
  TW_CHECK(tw::ticks_to_ns(0, 2, 3) == 666'666'666);

  Host host;
  Client c(host, TW_FORMAT_RGBA8, 512, 512);
  uint64_t frequency = 0;
  must(tw::session_queue(c.session)->GetTimestampFrequency(&frequency), "GetTimestampFrequency");
  TW_CHECK(tw::engine_bytes(c.session) == 12345);
  tw::PairTicks ticks;
  uint64_t last_end = 0;
  const auto check_ticks = [&] {
    TW_CHECK(tw::last_ticks(c.session, ticks));
    TW_CHECK(ticks.copy_begin >= last_end && ticks.copy_end > ticks.copy_begin);
    TW_CHECK(ticks.begin >= ticks.copy_end && ticks.end > ticks.begin);
    TW_CHECK(c.tween.gpu_ns > 0);
    TW_CHECK(c.tween.gpu_ns == tw::ticks_to_ns(ticks.begin, ticks.end, frequency));
    last_end = ticks.end;
  };
  TW_CHECK(c.feed(0) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  TW_CHECK(c.tween.gpu_ns == 0 && !tw::last_ticks(c.session, ticks));
  // One, two and then three results waiting, so that the slots come back in every order.
  uint64_t id = 1;
  for (int round = 0; round < 6; ++round) {
    const int waiting = round % 3 + 1;
    for (int i = 0; i < waiting; ++i) TW_CHECK(c.feed(id++) == TW_OK && c.drain(1));
    for (int i = 0; i < waiting; ++i) {
      TW_CHECK(c.take() == TW_OK);
      check_ticks();
      TW_CHECK(c.give(c.tween) == TW_OK);
    }
  }
  // Nothing is given before the work ended.
  const ComPtr<ID3D12Fence> gate = host.make_fence();
  ComPtr<ID3D12Resource> tex = c.texture();
  TW_CHECK(wait(host.fence.Get(), host.write(tex.Get(), id)));
  TW_CHECK(c.feed_raw(tex.Get(), id, gate.Get(), 1) == TW_OK);
  TW_CHECK(c.take() == TW_NOT_READY && c.tween.gpu_ns == 0);
  must(gate->Signal(1), "Signal");
  TW_CHECK(c.drain(1));
  TW_CHECK(c.take() == TW_OK);
  check_ticks();
  TW_CHECK(c.give(c.tween) == TW_OK);

  // Late: with its time if the work had ended, without it if it had not.
  constexpr int64_t kFar = 1'000'000 * kMs;
  TW_CHECK(c.feed(++id) == TW_OK && c.drain(1));
  TW_CHECK(c.take_hold(TW_REASON_LATE, kFar));
  check_ticks();
  TW_CHECK(c.tween.ready_fence == c.release.fence);
  TW_CHECK(c.tween.ready_value == c.release.value + 1 && c.tween.token == 0);
  TW_CHECK(c.give(c.tween) == TW_BAD_ARGUMENT);
  TW_CHECK(wait(host.fence.Get(), host.write(tex.Get(), ++id)));
  TW_CHECK(c.feed_raw(tex.Get(), id, gate.Get(), 2) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_LATE, kFar));
  TW_CHECK(c.tween.gpu_ns == 0 && !tw::last_ticks(c.session, ticks));
  // Unfinished, but its real end can still be waited for.
  ID3D12Fence* late_fence = c.tween.ready_fence;
  const uint64_t late_value = c.tween.ready_value;
  TW_CHECK(late_fence == c.release.fence && late_value == c.release.value + 1);
  TW_CHECK(late_fence != nullptr && !wait(late_fence, late_value, kBlockedMs));
  // The holds that have no GPU work have no fence.
  TW_CHECK(c.feed(++id) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_BUSY));
  TW_CHECK(c.tween.ready_fence == nullptr && c.tween.ready_value == 0);
  must(gate->Signal(2), "Signal");
  TW_CHECK(late_fence != nullptr && wait(late_fence, late_value));
  TW_CHECK(c.drain());
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

void test_give_back() {
  Host host;
  Client c(host);
  const ComPtr<ID3D12Fence> gate = host.make_fence();
  TW_CHECK(c.feed(0) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  tw_tween kept[3] = {};
  for (uint64_t id = 1; id <= 3; ++id) {
    TW_CHECK(c.tween_of(id));
    kept[id - 1] = c.tween;
  }
  // The host has every output: no stall and no overwrite, a hold.
  TW_CHECK(c.feed(4) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_BUSY));
  for (uint64_t i = 0; i < 3; ++i) TW_CHECK(host.holds(kept[i].texture, i));
  TW_CHECK(tw_close(c.session) == TW_OUTPUT_HELD);

  // Given back with a fence that the consumer has not signaled: the pair waits for it, the copy
  // of the picture does not, and nothing is written.
  for (const tw_tween& t : kept) TW_CHECK(c.give(t, gate.Get(), 1) == TW_OK);
  TW_CHECK(c.give(kept[0]) == TW_BAD_ARGUMENT);  // twice
  TW_CHECK(c.feed(5) == TW_OK);
  TW_CHECK(c.drain());
  TW_CHECK(!wait(c.release.fence, c.release.value + 1, kBlockedMs));
  TW_CHECK(c.take() == TW_NOT_READY);
  for (uint64_t i = 0; i < 3; ++i) TW_CHECK(host.holds(kept[i].texture, i));
  must(gate->Signal(1), "Signal");
  TW_CHECK(c.drain(1));
  TW_CHECK(c.take() == TW_OK);
  TW_CHECK(c.tween.texture == kept[0].texture && host.holds(c.tween.texture, 4));
  TW_CHECK(c.give(kept[0]) == TW_BAD_ARGUMENT);  // the old token of the same texture
  TW_CHECK(c.give(c.tween) == TW_OK);

  // With one output free now and two behind a fence, the free one is used: no stall.
  TW_CHECK(c.tween_of(6));
  const tw_tween first = c.tween;
  TW_CHECK(c.tween_of(7));
  const tw_tween second = c.tween;
  TW_CHECK(c.tween_of(8));
  TW_CHECK(c.give(first, gate.Get(), 2) == TW_OK);
  TW_CHECK(c.give(second, gate.Get(), 2) == TW_OK);
  TW_CHECK(c.give(c.tween) == TW_OK);
  const ID3D12Resource* free_one = c.tween.texture;
  TW_CHECK(c.tween_of(9));
  TW_CHECK(c.tween.texture == free_one);
  TW_CHECK(c.give(c.tween) == TW_OK);
  must(gate->Signal(2), "Signal");
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

void test_busy() {
  Host host;
  Client c(host);
  const ComPtr<ID3D12Fence> gate = host.make_fence();
  TW_CHECK(c.feed(0) == TW_OK && c.drain());
  ComPtr<ID3D12Resource> tex = c.texture();
  TW_CHECK(wait(host.fence.Get(), host.write(tex.Get(), 1)));
  TW_CHECK(c.feed_raw(tex.Get(), 1, gate.Get(), 1) == TW_OK);  // the pair is stuck
  TW_CHECK(c.feed(2) == TW_OK);  // accepted as history
  TW_CHECK(c.feed(3) == TW_OK);
  ID3D12Fence* last_fence = c.release.fence;
  const uint64_t last_value = c.release.value;
  TW_CHECK(c.feed(4) == TW_FULL);  // the four textures are in use: refused, and said so
  TW_CHECK(c.release.fence == nullptr);
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  TW_CHECK(c.take() == TW_NOT_READY);
  must(gate->Signal(1), "Signal");
  TW_CHECK(wait(last_fence, last_value));
  TW_CHECK(c.take() == TW_OK);
  TW_CHECK(c.tween.a_id == 0 && c.tween.b_id == 1);
  TW_CHECK(c.tween.texture != nullptr && host.holds(c.tween.texture, 0));
  TW_CHECK(c.give(c.tween) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_BUSY));
  TW_CHECK(c.tween.b_id == 2);
  TW_CHECK(c.take_hold(TW_REASON_BUSY));
  TW_CHECK(c.tween.b_id == 3);
  TW_CHECK(c.stats().holds[TW_REASON_BUSY] == 2);
  TW_CHECK(c.stats().full == 1);
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

void test_late() {
  Host host;
  Client c(host);
  const ComPtr<ID3D12Fence> gate = host.make_fence();
  const int64_t deadline = kInterval / 2 + kDelay + 2 * kMs;  // of the pair 0-1, default margin
  TW_CHECK(c.feed(0) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_FIRST, deadline + 1000));
  ComPtr<ID3D12Resource> tex = c.texture();
  TW_CHECK(wait(host.fence.Get(), host.write(tex.Get(), 1)));
  TW_CHECK(c.feed_raw(tex.Get(), 1, gate.Get(), 1) == TW_OK);
  TW_CHECK(c.take(deadline) == TW_NOT_READY);
  TW_CHECK(c.take_hold(TW_REASON_LATE, deadline + 1));
  TW_CHECK(c.take(deadline + 1) == TW_EMPTY);
  // Dropped, but the GPU still has it: nothing starts over it.
  TW_CHECK(c.feed(2) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_BUSY));
  must(gate->Signal(1), "Signal");
  TW_CHECK(c.drain());
  TW_CHECK(c.tween_of(3));
  TW_CHECK(c.tween.texture != nullptr && host.holds(c.tween.texture, 2));
  TW_CHECK(c.give(c.tween) == TW_OK);

  // Ready in time, taken exactly at the deadline and one nanosecond later.
  TW_CHECK(c.feed(4) == TW_OK && c.drain(1));
  TW_CHECK(c.take(deadline + 3 * kInterval) == TW_OK);
  TW_CHECK(c.give(c.tween) == TW_OK);
  TW_CHECK(c.feed(5) == TW_OK && c.drain(1));
  TW_CHECK(c.take_hold(TW_REASON_LATE, deadline + 4 * kInterval + 1));
  TW_CHECK(c.stats().holds[TW_REASON_LATE] == 2 && c.stats().delivered == 2);
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

void test_rules() {
  Host host;
  Client c(host);
  TW_CHECK(c.feed(10) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  TW_CHECK(c.feed(11, TW_PICTURE_REPEAT) == TW_OK);
  TW_CHECK(c.release.fence == nullptr);
  TW_CHECK(c.feed(10) == TW_BAD_ORDER);
  TW_CHECK(c.release.fence == nullptr);
  TW_CHECK(c.take() == TW_EMPTY);
  TW_CHECK(c.tween_of(11));  // the history was kept
  TW_CHECK(c.tween.a_id == 10 && host.holds(c.tween.texture, 10));
  TW_CHECK(c.give(c.tween) == TW_OK);
  TW_CHECK(c.feed(12, TW_PICTURE_DISCONTINUITY) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_DISCONTINUITY));
  TW_CHECK(c.feed(14) == TW_OK && c.drain());  // two intervals
  TW_CHECK(c.take_hold(TW_REASON_GAP));
  c.control.copy_b = true;
  TW_CHECK(c.tween_of(15));
  TW_CHECK(c.tween.a_id == 14 && host.holds(c.tween.texture, 15));
  TW_CHECK(c.give(c.tween) == TW_OK);
  const tw_stats s = c.stats();
  TW_CHECK(s.accepted == 5 && s.repeats == 1 && s.bad_order == 1 && s.pairs == 2);
  TW_CHECK(s.delivered == 2 && s.waiting == 0);
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

// tw_close returned TW_TIMEOUT after about 2 s.
void check_timeout(Client& c) {
  const double start = now_ms();
  TW_CHECK(c.close() == TW_TIMEOUT);
  const double ms = now_ms() - start;
  std::printf("close returned after %.0f ms\n", ms);
  TW_CHECK(ms >= 1900 && ms < 3500);
  TW_CHECK(c.control.alive == 1);  // nothing was freed
}

void test_close_timeout() {
  Host host;
  Client c(host);
  const ComPtr<ID3D12Fence> gate = host.make_fence();
  ComPtr<ID3D12Resource> tex = c.texture();
  TW_CHECK(c.feed_raw(tex.Get(), 0, gate.Get(), 1) == TW_OK);
  const ComPtr<ID3D12Fence> fence = c.release.fence;
  check_timeout(c);
  // The leaked objects still work: the GPU is not left stuck, or with freed memory.
  tex.Reset();
  must(gate->Signal(1), "Signal");
  TW_CHECK(wait(fence.Get(), c.release.value));
  TW_CHECK(SUCCEEDED(host.device->GetDeviceRemovedReason()));
  TW_CHECK(host.errors() == 0);
}

// The session is done, but the consumer still reads an output that was given back.
void test_close_consumer() {
  Host host;
  Client c(host);
  const ComPtr<ID3D12Fence> gate = host.make_fence();
  TW_CHECK(c.feed(0) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  TW_CHECK(c.tween_of(1));
  ID3D12Resource* out = c.tween.texture;
  TW_CHECK(c.give(c.tween, gate.Get(), 1) == TW_OK);
  check_timeout(c);
  TW_CHECK(host.holds(out, 0));
  must(gate->Signal(1), "Signal");
  TW_CHECK(host.errors() == 0);
}

void test_two_sessions() {
  Host host;
  Client a(host, TW_FORMAT_RGBA8);
  Client b(host, TW_FORMAT_NV12, 64, 64);
  const ComPtr<ID3D12Fence> gate = host.make_fence();
  b.control.copy_b = true;
  TW_CHECK(a.feed(0) == TW_OK && b.feed(100) == TW_OK);
  TW_CHECK(a.take_hold(TW_REASON_FIRST) && b.take_hold(TW_REASON_FIRST));
  for (uint64_t i = 1; i <= 4; ++i) {
    TW_CHECK(a.feed(i) == TW_OK && b.feed(100 + i) == TW_OK);
    TW_CHECK(a.drain(1) && b.drain(1));
    TW_CHECK(a.take() == TW_OK && b.take() == TW_OK);
    TW_CHECK(host.holds(a.tween.texture, i - 1));
    TW_CHECK(host.holds(b.tween.texture, 100 + i));
    TW_CHECK(a.give(a.tween) == TW_OK && b.give(b.tween) == TW_OK);
  }
  // One that is stuck does not hold the other.
  ComPtr<ID3D12Resource> tex = a.texture();
  TW_CHECK(a.feed_raw(tex.Get(), 5, gate.Get(), 1) == TW_OK);
  TW_CHECK(b.tween_of(105));
  TW_CHECK(a.take() == TW_NOT_READY);
  TW_CHECK(b.give(b.tween) == TW_OK);
  TW_CHECK(b.close() == TW_OK);
  must(gate->Signal(1), "Signal");
  TW_CHECK(a.drain(1));
  TW_CHECK(a.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

void test_engine() {
  Host host;
  Client c(host);
  TW_CHECK(c.feed(0) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  for (uint64_t id = 1; id <= 5; ++id) {
    c.control.hold = true;
    TW_CHECK(c.feed(id) == TW_OK && c.drain());
    TW_CHECK(c.take_hold(TW_REASON_ENGINE));
  }
  c.control.hold = false;
  TW_CHECK(c.stats().pairs == 0 && c.stats().holds[TW_REASON_ENGINE] == 5);
  TW_CHECK(c.tween_of(6));
  TW_CHECK(host.holds(c.tween.texture, 5));
  TW_CHECK(c.give(c.tween) == TW_OK);

  // An exception does not cross the C boundary; the session only accepts tw_close afterwards.
  c.control.fail = true;
  TW_CHECK(c.feed(7) == TW_FAILED);
  TW_CHECK(c.release.fence != nullptr && c.drain());  // the copy was submitted
  c.control.fail = false;
  TW_CHECK(c.feed(8) == TW_FAILED);
  TW_CHECK(c.take() == TW_FAILED);
  TW_CHECK(c.give(c.tween) == TW_FAILED);
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(c.control.alive == 0);
  TW_CHECK(host.errors() == 0);
}

// Content, order and flags with an external engine; every output is used again and again.
void test_external(uint32_t format) {
  Host host;
  ExternalControl e;
  Client c(host, e, format, 162, 90);
  TW_CHECK(c.feed(0) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  tw::PairTicks ticks;
  for (uint64_t id = 1; id <= 12; ++id) {
    e.copy_b = id % 3 != 0;
    TW_CHECK(c.tween_of(id));
    // The GPU time is not available; the time of its end and of the copy of the picture are.
    TW_CHECK(c.tween.gpu_ns == 0 && tw::last_ticks(c.session, ticks));
    TW_CHECK(ticks.begin == ticks.end && ticks.copy_end > ticks.copy_begin);
    TW_CHECK(ticks.end > ticks.copy_end);
    TW_CHECK(host.holds(c.tween.texture, e.copy_b ? id : id - 1));
    TW_CHECK(c.give(c.tween, host.fence.Get(), host.value) == TW_OK);
  }
  TW_CHECK(e.calls == "xccccccccccc");
  // A cut, and a repeat, which is none.
  e.copy_b = false;
  TW_CHECK(c.feed(13, TW_PICTURE_DISCONTINUITY) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_DISCONTINUITY));
  TW_CHECK(c.tween_of(14) && host.holds(c.tween.texture, 13) && c.give(c.tween) == TW_OK);
  TW_CHECK(c.feed(14, TW_PICTURE_REPEAT) == TW_OK);
  TW_CHECK(c.tween_of(15) && host.holds(c.tween.texture, 14) && c.give(c.tween) == TW_OK);
  TW_CHECK(e.calls == "xcccccccccccxc");
  TW_CHECK(c.close() == TW_OK && e.alive == 0);
  TW_CHECK(host.errors() == 0);
}

// No part of the session goes ahead of the engine: not the result, and not the pictures it reads.
void test_external_gates() {
  Host host;
  ExternalControl e;
  Client c(host, e);
  TW_CHECK(c.feed(0) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  TW_CHECK(c.tween_of(1) && c.give(c.tween) == TW_OK);

  // The engine waits for the picture, and nobody waits on the CPU.
  const ComPtr<ID3D12Fence> ready = host.make_fence();
  ComPtr<ID3D12Resource> tex = c.texture();
  TW_CHECK(wait(host.fence.Get(), host.write(tex.Get(), 100)));
  const uint64_t written = host.write(tex.Get(), 2, ready.Get(), 1);
  TW_CHECK(c.feed_raw(tex.Get(), 2, host.fence.Get(), written) == TW_OK);
  TW_CHECK(!wait(c.release.fence, c.release.value, kBlockedMs) && c.take() == TW_NOT_READY);
  must(ready->Signal(1), "Signal");
  TW_CHECK(c.drain(1) && c.take() == TW_OK && host.holds(c.tween.texture, 2));
  TW_CHECK(c.give(c.tween) == TW_OK);

  // The result is late. The picture is released all the same.
  e.gate = host.make_fence();
  e.gate_value = 1;
  TW_CHECK(c.feed(3) == TW_OK && c.drain());
  TW_CHECK(!wait(c.release.fence, c.release.value + 1, kBlockedMs) && c.take() == TW_NOT_READY);
  must(e.gate->Signal(1), "Signal");
  TW_CHECK(c.drain(1) && c.take() == TW_OK && host.holds(c.tween.texture, 3));
  TW_CHECK(c.give(c.tween) == TW_OK);

  // Still reading picture 4 after the result: its slot is not used again before that.
  e.late = host.make_fence();
  e.late_value = 1;
  TW_CHECK(c.feed(4) == TW_OK && c.drain());
  TW_CHECK(!wait(c.release.fence, c.release.value + 1, kBlockedMs) && c.take() == TW_NOT_READY);
  int more = 0;
  tw_status status = TW_OK;
  for (uint64_t id = 5; id < 12 && status == TW_OK; ++id) {
    status = c.feed(id);
    if (status == TW_OK) {
      ++more;
    }
  }
  TW_CHECK(status == TW_FULL && more >= 1);  // 4 slots, 2 in use, 1 the last picture
  must(e.late->Signal(1), "Signal");
  const double limit = now_ms() + kWaitMs;
  while (c.take() == TW_NOT_READY && now_ms() < limit) Sleep(1);
  TW_CHECK(c.tween.b_id == 4 && c.tween.texture != nullptr && host.holds(c.tween.texture, 4));
  TW_CHECK(host.holds(e.second.Get(), 4));
  TW_CHECK(c.give(c.tween) == TW_OK);
  for (int i = 0; i < more; ++i) TW_CHECK(c.take_hold(TW_REASON_BUSY));
  // The next pair is told that some were skipped.
  e.late.Reset();
  e.copy_b = false;
  const uint64_t last = 4 + static_cast<uint64_t>(more);
  TW_CHECK(c.tween_of(last + 1) && host.holds(c.tween.texture, last));
  TW_CHECK(c.give(c.tween) == TW_OK);
  TW_CHECK(e.calls == "xcccx");
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

// The output is not overwritten while its consumer reads it, and the input is free at its release.
void test_external_fences() {
  Host host;
  ExternalControl e;
  Client c(host, e, TW_FORMAT_RGBA8, 1024, 1024);
  ComPtr<ID3D12Resource> tex = c.texture();
  for (uint64_t id = 0; id < 10; ++id) {
    beat();
    const ComPtr<ID3D12Fence> gate = host.make_fence();
    TW_CHECK(wait(host.fence.Get(), host.write(tex.Get(), id)));
    TW_CHECK(c.feed_raw(tex.Get(), id, gate.Get(), 1) == TW_OK);
    const uint64_t overwritten = host.write(tex.Get(), id + 1000, c.release.fence, c.release.value);
    must(gate->Signal(1), "Signal");
    TW_CHECK(wait(host.fence.Get(), overwritten));
    if (id == 0) {
      TW_CHECK(c.take_hold(TW_REASON_FIRST));
      continue;
    }
    TW_CHECK(c.drain(1) && c.take() == TW_OK && host.holds(c.tween.texture, id));
    TW_CHECK(c.give(c.tween) == TW_OK);
  }
  // Every output with a consumer that is not done.
  const ComPtr<ID3D12Fence> consumer = host.make_fence();
  tw_tween kept[3] = {};
  for (uint64_t i = 0; i < 3; ++i) {
    TW_CHECK(c.tween_of(10 + i));
    kept[i] = c.tween;
  }
  for (const tw_tween& t : kept) TW_CHECK(c.give(t, consumer.Get(), 1) == TW_OK);
  TW_CHECK(c.feed(13) == TW_OK && c.drain());
  TW_CHECK(!wait(c.release.fence, c.release.value + 1, kBlockedMs));
  for (uint64_t i = 0; i < 3; ++i) TW_CHECK(host.holds(kept[i].texture, 10 + i));
  must(consumer->Signal(1), "Signal");
  TW_CHECK(c.drain(1) && c.take() == TW_OK && host.holds(c.tween.texture, 13));
  TW_CHECK(c.give(c.tween) == TW_OK);
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(host.errors() == 0);
}

// Holds, with and without GPU work. The pictures come back to COMMON (the debug layer looks).
void test_external_hold() {
  Host host;
  ExternalControl e;
  Client c(host, e);
  TW_CHECK(c.feed(0) == TW_OK && c.drain());
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  for (uint64_t id = 1; id <= 8; ++id) {
    e.refuse = id % 2 == 0;
    e.hold = !e.refuse;
    TW_CHECK(c.feed(id) == TW_OK && c.drain(e.hold ? 1 : 0));
    TW_CHECK(c.take_hold(TW_REASON_ENGINE));
  }
  TW_CHECK(c.stats().pairs == 0 && c.stats().holds[TW_REASON_ENGINE] == 8);
  TW_CHECK(e.calls == "xccccccc");
  // A hold whose work has not ended keeps the next pair out.
  e.refuse = false;
  e.hold = true;
  e.late = host.make_fence();
  e.late_value = 1;
  TW_CHECK(c.feed(9) == TW_OK && c.take_hold(TW_REASON_ENGINE));
  TW_CHECK(c.feed(10) == TW_OK && c.take_hold(TW_REASON_BUSY));
  must(e.late->Signal(1), "Signal");
  TW_CHECK(c.drain());
  e.late.Reset();
  e.hold = false;
  TW_CHECK(c.tween_of(11) && host.holds(c.tween.texture, 11) && c.give(c.tween) == TW_OK);
  TW_CHECK(c.close() == TW_OK && e.alive == 0);
  TW_CHECK(host.errors() == 0);
}

// What was submitted before a failure is not tracked, so nothing may be freed.
void test_external_failure() {
  Host host;
  for (int kind = 0; kind < 3; ++kind) {
    ExternalControl e;
    Client c(host, e);
    TW_CHECK(c.feed(0) == TW_OK && c.take_hold(TW_REASON_FIRST));
    TW_CHECK(c.tween_of(1) && c.give(c.tween) == TW_OK);
    e.fail_early = kind == 0;
    e.fail = kind == 1;
    e.throws = kind == 2;
    TW_CHECK(c.feed(2) == TW_FAILED);
    TW_CHECK(c.release.fence != nullptr && c.drain());
    TW_CHECK(c.feed(3) == TW_FAILED && c.take() == TW_FAILED);
    TW_CHECK(c.close() == (kind == 0 ? TW_OK : TW_FAILED));
    TW_CHECK(e.alive == (kind == 0 ? 0 : 1));
    Sleep(50);  // the engine of the leaked session may still be working
  }
  TW_CHECK(host.errors() == 0);
}

// Closing with work in flight waits for it; after 2 s everything is leaked.
void test_external_close() {
  Host host;
  for (const bool opens : {true, false}) {
    ExternalControl e;
    Client c(host, e);
    e.gate = host.make_fence();
    e.gate_value = 1;
    TW_CHECK(c.feed(0) == TW_OK && c.feed(1) == TW_OK);
    if (opens) must(e.gate->Signal(1), "Signal");
    TW_CHECK(c.close() == (opens ? TW_OK : TW_TIMEOUT));
    TW_CHECK(e.alive == (opens ? 0 : 1));
    must(e.gate->Signal(1), "Signal");
    Sleep(50);
  }
  TW_CHECK(SUCCEEDED(host.device->GetDeviceRemovedReason()));
  TW_CHECK(host.errors() == 0);
}

void test_external_lost() {
  Host host;
  ExternalControl e;
  Client c(host, e);
  TW_CHECK(c.feed(0) == TW_OK && c.take_hold(TW_REASON_FIRST));
  TW_CHECK(c.tween_of(1));
  TW_CHECK(host.errors() == 0);
  ComPtr<ID3D12Resource> tex = c.texture();
  ComPtr<ID3D12Device5> device5;
  must(host.device.As(&device5), "ID3D12Device5");
  device5->RemoveDevice();
  TW_CHECK(c.feed_raw(tex.Get(), 2, host.fence.Get(), 0) == TW_DEVICE_LOST);
  TW_CHECK(c.take() == TW_DEVICE_LOST);
  TW_CHECK(c.close() == TW_OK && e.alive == 0);
}

void test_lost() {
  Host host;
  Client c(host);
  TW_CHECK(c.feed(0) == TW_OK);
  TW_CHECK(c.take_hold(TW_REASON_FIRST));
  TW_CHECK(c.tween_of(1));  // kept: a lost session closes anyway
  const tw_tween kept = c.tween;
  TW_CHECK(host.errors() == 0);
  ComPtr<ID3D12Resource> tex = c.texture();
  ComPtr<ID3D12Device5> device5;
  must(host.device.As(&device5), "ID3D12Device5");
  device5->RemoveDevice();
  for (int i = 0; i < 2; ++i) {
    TW_CHECK(c.feed_raw(tex.Get(), 2, host.fence.Get(), 0) == TW_DEVICE_LOST);
    TW_CHECK(c.take() == TW_DEVICE_LOST);
    TW_CHECK(c.give(kept) == TW_DEVICE_LOST);
    tw_stats s = {};
    s.size = sizeof(s);
    TW_CHECK(tw_stats_read(c.session, &s) == TW_DEVICE_LOST);
  }
  tw_session* none = nullptr;
  Control control;
  TW_CHECK(tw::open_session(&c.setup, std::make_unique<CopyEngine>(control), &none) ==
           TW_DEVICE_LOST);
  const double start = now_ms();
  TW_CHECK(c.close() == TW_OK);
  TW_CHECK(now_ms() - start < 1000);
  TW_CHECK(c.control.alive == 0);
}

void print_times(const char* what, std::vector<double> ms) {
  if (ms.empty()) return;
  std::sort(ms.begin(), ms.end());
  // Nearest rank.
  const auto at = [&](size_t percent) { return ms[(ms.size() * percent + 99) / 100 - 1]; };
  std::printf("%s: n=%zu p50=%.4f p95=%.4f p99=%.4f max=%.4f ms\n", what, ms.size(), at(50),
              at(95), at(99), ms.back());
}

// 300 pairs of 4K at 30 per second, no debug layer. The engine is a copy of A, so the numbers are
// the cost of the plumbing and of two copies, not of a generator.
void test_pace() {
  constexpr int kPairs = 300;
  constexpr double kPeriodMs = 1000.0 / 30;
  Host host(false);
  Client c(host, TW_FORMAT_RGBA8, 3840, 2160);
  std::vector<ComPtr<ID3D12Resource>> inputs;
  for (uint64_t i = 0; i < 2; ++i) {
    inputs.push_back(c.texture());
    TW_CHECK(wait(host.fence.Get(), host.write(inputs.back().Get(), i)));
  }
  std::vector<double> feed_ms, ready_ms, take_ms;
  feed_ms.reserve(kPairs + 1);
  uint64_t peak = 0;
  const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  const double origin = now_ms();
  int ok = 0;
  for (int i = 0; i <= kPairs; ++i) {
    beat();
    const double due = origin + i * kPeriodMs;
    while (now_ms() < due) Sleep(now_ms() < due - 2 ? 1 : 0);
    tw_picture p = {};
    p.size = sizeof(p);
    p.texture = inputs[static_cast<size_t>(i % 2)].Get();
    p.ready_fence = host.fence.Get();
    p.ready_value = host.value;
    p.time_ns = static_cast<int64_t>(i * kPeriodMs * 1e6);
    p.id = static_cast<uint64_t>(i);
    tw_release r = {};
    r.size = sizeof(r);
    const double start = now_ms();
    const tw_status fed = tw_feed(c.session, &p, &r);
    const double after = now_ms();
    TW_CHECK(fed == TW_OK);
    if (fed != TW_OK) break;
    c.release = r;
    const uint64_t done = r.value + (i > 0 ? 1 : 0);
    if (r.fence->GetCompletedValue() < done) {
      must(r.fence->SetEventOnCompletion(done, event), "SetEventOnCompletion");
      if (WaitForSingleObject(event, 2000) != WAIT_OBJECT_0) {
        TW_CHECK(!"the pair did not finish");
        break;
      }
    }
    const double ready = now_ms();
    if (i > 0) {
      feed_ms.push_back(after - start);
      ready_ms.push_back(ready - start);
    }
    const int64_t now = static_cast<int64_t>((now_ms() - origin) * 1e6);
    const double take_start = now_ms();
    tw_tween t = {};
    t.size = sizeof(t);
    const tw_status taken = tw_take(c.session, now, &t);
    const double took = now_ms() - take_start;
    TW_CHECK(taken == (i == 0 ? TW_HOLD : TW_OK));
    if (i > 0) take_ms.push_back(took);
    if (taken == TW_OK) {
      ++ok;
      // Two textures in turn: their content is the parity of the id.
      if (i == 1 || i == kPairs) TW_CHECK(host.holds(t.texture, t.a_id % 2));
      TW_CHECK(c.give(t) == TW_OK);
    }
    DXGI_QUERY_VIDEO_MEMORY_INFO memory = {};
    if (SUCCEEDED(host.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL,
                                                     &memory))) {
      peak = std::max(peak, static_cast<uint64_t>(memory.CurrentUsage));
    }
  }
  const double total = now_ms() - origin;
  const tw_stats s = c.stats();
  std::printf("%d tweens of %d pairs in %.2f s; late %llu, busy %llu\n", ok, kPairs, total / 1000,
              s.holds[TW_REASON_LATE], s.holds[TW_REASON_BUSY]);
  print_times("tw_feed, CPU", feed_ms);
  print_times("tw_take, CPU", take_ms);
  print_times("feed to fence ready", ready_ms);
  std::printf("session %.1f MiB, peak of the process %.1f MiB\n",
              static_cast<double>(s.vram_bytes) / 1048576.0, static_cast<double>(peak) / 1048576.0);
  TW_CHECK(c.close() == TW_OK);
}

// The instrument check: the debug layer must see a wrong resource state, or the zero errors of the
// other cases would mean nothing.
void test_debug_layer() {
  Host host;
  if (g_hardware || !host.debug_layer()) return;  // wrong on purpose: not for a real GPU
  ComPtr<ID3D12Resource> tex = host.make_texture(64, 64, DXGI_FORMAT_R8G8B8A8_UNORM);
  D3D12_COMMAND_QUEUE_DESC desc = {};
  desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
  ComPtr<ID3D12CommandQueue> queue;
  must(host.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  must(host.device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)),
       "CreateCommandAllocator");
  const D3D12_RESOURCE_BARRIER wrong = barrier(tex.Get(), D3D12_RESOURCE_STATE_COMMON,
                                               D3D12_RESOURCE_STATE_COPY_DEST);
  must(host.device->CreateCommandList(0, desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
       "CreateCommandList");
  list->ResourceBarrier(1, &wrong);
  must(list->Close(), "Close");
  TW_CHECK(host.errors() == 0);
  ID3D12CommandList* lists[] = {list.Get()};
  for (int i = 0; i < 2; ++i) queue->ExecuteCommandLists(1, lists);  // the second one is wrong
  const ComPtr<ID3D12Fence> done = host.make_fence();
  must(queue->Signal(done.Get(), 1), "Signal");
  TW_CHECK(wait(done.Get(), 1));
  std::puts("errors are expected here:");
  TW_CHECK(host.errors() > 0);
}

struct Case {
  std::string_view name;
  void (*run)();
};
constexpr Case kCases[] = {
    {"debug_layer", test_debug_layer},
    {"setup", test_setup},
    {"content_rgba8", [] { test_content(TW_FORMAT_RGBA8); }},
    {"content_nv12", [] { test_content(TW_FORMAT_NV12); }},
    {"late_fence", test_late_fence},
    {"release_fence", test_release_fence},
    {"gpu_time", test_gpu_time},
    {"give_back", test_give_back},
    {"busy", test_busy},
    {"late", test_late},
    {"rules", test_rules},
    {"close_timeout", test_close_timeout},
    {"close_consumer", test_close_consumer},
    {"two_sessions", test_two_sessions},
    {"engine", test_engine},
    {"lost", test_lost},
    {"external_rgba8", [] { test_external(TW_FORMAT_RGBA8); }},
    {"external_nv12", [] { test_external(TW_FORMAT_NV12); }},
    {"external_gates", test_external_gates},
    {"external_fences", test_external_fences},
    {"external_hold", test_external_hold},
    {"external_failure", test_external_failure},
    {"external_close", test_external_close},
    {"external_lost", test_external_lost},
    {"pace", test_pace},
};

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string_view name = argc > 1 ? argv[1] : "";
  g_hardware = argc == 4 && std::string_view(argv[2]) == "--adapter" &&
               std::string_view(argv[3]) == "hardware";
  if (argc != 2 && !g_hardware) {
    std::fputs("usage: core_gpu_test <case> [--adapter hardware]\n", stderr);
    return 2;
  }
  if (g_hardware && !tw::gpu_allowed()) return tw::kExitGpuNotAllowed;
  const tw::Handle thread(CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr));
  for (const Case& c : kCases) {
    if (c.name != name) continue;
    beat();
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
