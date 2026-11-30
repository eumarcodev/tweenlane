// The hold and blend engines on a Direct3D 12 device, through the public tw_open.
// Usage: engines_gpu_test <case> [--adapter hardware]
// Without the option it runs on WARP. The hardware run goes under tw-guard.

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "engines/blend.h"
#include "tweenlane/tweenlane.h"
#include "gpu_gate.h"
#include "win_process.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kInterval = 33 * kMs;
constexpr int64_t kDelay = 100 * kMs;
constexpr DWORD kWaitMs = 10000;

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

// ---- Pictures on the CPU: the bytes of each plane, tightly packed. ----

struct Image {
  uint32_t format = TW_FORMAT_RGBA8;
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> planes[2];
};

uint32_t plane_count(uint32_t format) { return format == TW_FORMAT_NV12 ? 2u : 1u; }
// Bytes per texel of the plane (the components that the shader sees).
uint32_t components(uint32_t format, uint32_t plane) {
  return format == TW_FORMAT_NV12 ? (plane == 0 ? 1u : 2u) : 4u;
}
uint32_t plane_width(uint32_t format, uint32_t width, uint32_t plane) {
  return format == TW_FORMAT_NV12 && plane == 1 ? width / 2 : width;
}
uint32_t plane_height(uint32_t format, uint32_t height, uint32_t plane) {
  return format == TW_FORMAT_NV12 && plane == 1 ? height / 2 : height;
}

Image make_image(uint32_t format, uint32_t width, uint32_t height) {
  Image image;
  image.format = format;
  image.width = width;
  image.height = height;
  for (uint32_t p = 0; p < plane_count(format); ++p) {
    image.planes[p].assign(static_cast<size_t>(plane_width(format, width, p)) *
                               plane_height(format, height, p) * components(format, p),
                           0);
  }
  return image;
}

struct Random {
  uint64_t state;
  uint32_t next() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<uint32_t>(state >> 16);
  }
};

Image random_image(uint32_t format, uint32_t width, uint32_t height, uint64_t seed,
                   bool extremes = false) {
  Image image = make_image(format, width, height);
  Random random{seed * 0x9E3779B97F4A7C15ull + 1};
  for (std::vector<uint8_t>& plane : image.planes) {
    for (uint8_t& byte : plane) {
      byte = extremes ? ((random.next() & 1) != 0 ? 255 : 0) : static_cast<uint8_t>(random.next());
    }
  }
  return image;
}

// Pair k = (a, b) for every texel and component, so all 65,536 pairs of bytes are met (the planes
// need at least that many texels). The components are shifted so they differ from each other.
void fill_pairs(Image& a, Image& b) {
  for (uint32_t p = 0; p < plane_count(a.format); ++p) {
    const uint32_t c = components(a.format, p);
    const size_t texels = a.planes[p].size() / c;
    for (size_t t = 0; t < texels; ++t) {
      for (uint32_t i = 0; i < c; ++i) {
        const uint32_t k = static_cast<uint32_t>((t + i * 257) % 65536);
        a.planes[p][t * c + i] = static_cast<uint8_t>(k >> 8);
        b.planes[p][t * c + i] = static_cast<uint8_t>(k & 255);
      }
    }
  }
}

// What blend must produce: every byte of every plane, (a + b + 1) >> 1.
Image blend_on_cpu(const Image& a, const Image& b) {
  Image out = a;
  for (uint32_t p = 0; p < plane_count(a.format); ++p) {
    for (size_t i = 0; i < out.planes[p].size(); ++i) {
      out.planes[p][i] = static_cast<uint8_t>((a.planes[p][i] + b.planes[p][i] + 1) >> 1);
    }
  }
  return out;
}

Image hold_on_cpu(const Image& a, const Image&) { return a; }

struct Diff {
  uint64_t bad = 0;
  int max = 0;
  uint64_t bytes = 0;
};

void compare(const Image& got, const Image& want, Diff& diff) {
  for (uint32_t p = 0; p < plane_count(want.format); ++p) {
    TW_CHECK(got.planes[p].size() == want.planes[p].size());
    if (got.planes[p].size() != want.planes[p].size()) return;
    for (size_t i = 0; i < want.planes[p].size(); ++i) {
      const int error = std::abs(static_cast<int>(got.planes[p][i]) - want.planes[p][i]);
      if (error != 0) ++diff.bad;
      diff.max = std::max(diff.max, error);
    }
    diff.bytes += want.planes[p].size();
  }
}

// ---- The host: a device, a direct queue, textures written and read through the CPU. ----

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
    must(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
  }

  ~Host() { wait(fence.Get(), value); }

  ComPtr<ID3D12Resource> make_texture(uint32_t width, uint32_t height, uint32_t format) {
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format == TW_FORMAT_NV12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_R8G8B8A8_UNORM;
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

  // Writes the image, on the GPU, and waits until it is there. The texture is left in COMMON.
  void write(ID3D12Resource* texture, const Image& image) {
    const Layout layout(device.Get(), texture);
    ComPtr<ID3D12Resource> buffer = make_buffer(layout.total, D3D12_HEAP_TYPE_UPLOAD);
    uint8_t* bytes = nullptr;
    must(buffer->Map(0, nullptr, reinterpret_cast<void**>(&bytes)), "Map");
    layout.each_row([&](uint32_t plane, uint32_t y, uint64_t offset, uint32_t row) {
      std::memcpy(bytes + offset, image.planes[plane].data() + static_cast<size_t>(y) * row, row);
    });
    buffer->Unmap(0, nullptr);
    run_copy(texture, buffer.Get(), layout, true);
  }

  Image read(ID3D12Resource* texture, uint32_t format, uint32_t width, uint32_t height) {
    const Layout layout(device.Get(), texture);
    ComPtr<ID3D12Resource> buffer = make_buffer(layout.total, D3D12_HEAP_TYPE_READBACK);
    run_copy(texture, buffer.Get(), layout, false);
    uint8_t* bytes = nullptr;
    must(buffer->Map(0, nullptr, reinterpret_cast<void**>(&bytes)), "Map");
    Image image = make_image(format, width, height);
    layout.each_row([&](uint32_t plane, uint32_t y, uint64_t offset, uint32_t row) {
      std::memcpy(image.planes[plane].data() + static_cast<size_t>(y) * row, bytes + offset, row);
    });
    buffer->Unmap(0, nullptr);
    return image;
  }

  // Errors and corruption reported by the debug layer (and forgotten afterwards).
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

  void run_copy(ID3D12Resource* texture, ID3D12Resource* buffer, const Layout& layout,
                bool to_texture) {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    must(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)),
         "CreateCommandAllocator");
    must(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                   IID_PPV_ARGS(&list)),
         "CreateCommandList");
    const D3D12_RESOURCE_STATES state =
        to_texture ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE;
    D3D12_RESOURCE_BARRIER to = barrier(texture, D3D12_RESOURCE_STATE_COMMON, state);
    list->ResourceBarrier(1, &to);
    for (uint32_t plane = 0; plane < layout.planes; ++plane) {
      D3D12_TEXTURE_COPY_LOCATION tex = {};
      tex.pResource = texture;
      tex.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      tex.SubresourceIndex = plane;
      D3D12_TEXTURE_COPY_LOCATION buf = {};
      buf.pResource = buffer;
      buf.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      buf.PlacedFootprint = layout.footprints[plane];
      list->CopyTextureRegion(to_texture ? &tex : &buf, 0, 0, 0, to_texture ? &buf : &tex,
                              nullptr);
    }
    D3D12_RESOURCE_BARRIER back = barrier(texture, state, D3D12_RESOURCE_STATE_COMMON);
    list->ResourceBarrier(1, &back);
    must(list->Close(), "Close");
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    must(queue->Signal(fence.Get(), ++value), "Signal");
    if (!wait(fence.Get(), value)) throw std::runtime_error("the host copy did not finish");
  }

  ComPtr<ID3D12InfoQueue> messages_;
};

// ---- One session with a real engine, and what the host remembers about it. ----

using Expected = Image (*)(const Image&, const Image&);

class Client {
 public:
  Client(Host& host, uint32_t engine, uint32_t format, uint32_t width, uint32_t height,
         Expected expected)
      : host_(host), expected_(expected) {
    setup_.size = sizeof(setup_);
    setup_.width = width;
    setup_.height = height;
    setup_.format = format;
    setup_.color = TW_COLOR_SDR_BT709;
    setup_.engine = engine;
    setup_.device = host.device.Get();
    setup_.interval_ns = kInterval;
    setup_.delay_ns = kDelay;
    const tw_status status = tw_open(&setup_, &session_);
    if (status != TW_OK) throw std::runtime_error("tw_open: " + std::to_string(status));
  }
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;
  ~Client() {
    if (session_ != nullptr) TW_CHECK(close());
  }

  // Feeds picture `id` (its time is id * interval), waits for the pair, takes the tween, compares
  // it with what `expected` makes of the last two pictures. Outputs are kept for a while, in
  // turns, so that the three of them rotate in many orders; one that is kept must not change.
  void step(uint64_t id, const Image& image, Diff& diff, int keep = 1) {
    beat();
    ComPtr<ID3D12Resource> texture = host_.make_texture(setup_.width, setup_.height, setup_.format);
    host_.write(texture.Get(), image);
    tw_picture picture = {};
    picture.size = sizeof(picture);
    picture.texture = texture.Get();
    picture.ready_fence = host_.fence.Get();
    picture.ready_value = host_.value;
    picture.time_ns = static_cast<int64_t>(id) * kInterval;
    picture.id = id;
    tw_release release = {};
    release.size = sizeof(release);
    TW_CHECK(tw_feed(session_, &picture, &release) == TW_OK);
    tw_tween tween = {};
    tween.size = sizeof(tween);
    if (id == 0) {
      TW_CHECK(tw_take(session_, 0, &tween) == TW_HOLD && tween.reason == TW_REASON_FIRST);
      TW_CHECK(release.fence != nullptr && wait(release.fence, release.value));
      images_[id] = image;
      return;
    }
    TW_CHECK(release.fence != nullptr && wait(release.fence, release.value + 1));  // copy, pair
    const tw_status taken = tw_take(session_, 0, &tween);
    TW_CHECK(taken == TW_OK);
    TW_CHECK(tween.a_id == id - 1 && tween.b_id == id);
    images_[id] = image;
    if (taken == TW_OK) {
      const Image want = expected_(images_.at(id - 1), image);
      compare(host_.read(tween.texture, setup_.format, setup_.width, setup_.height), want, diff);
      held_.push_back({tween, want});
    }
    images_.erase(images_.begin(), images_.lower_bound(id));
    while (held_.size() > static_cast<size_t>(keep)) give_oldest(diff);
  }

  bool close() {
    Diff ignored;
    while (!held_.empty()) give_oldest(ignored);
    const tw_status status = tw_close(session_);
    session_ = nullptr;
    return status == TW_OK;
  }

  tw_session* session() const { return session_; }
  const tw_setup& setup() const { return setup_; }

 private:
  struct Held {
    tw_tween tween;
    Image want;
  };

  void give_oldest(Diff& diff) {
    const Held held = held_.front();
    held_.pop_front();
    // Kept outputs are still what they were: nobody wrote over them.
    compare(host_.read(held.tween.texture, setup_.format, setup_.width, setup_.height), held.want,
            diff);
    TW_CHECK(tw_give_back(session_, &held.tween, nullptr, 0) == TW_OK);
  }

  Host& host_;
  Expected expected_;
  tw_setup setup_ = {};
  tw_session* session_ = nullptr;
  std::map<uint64_t, Image> images_;
  std::deque<Held> held_;
};

void report(const char* what, const Diff& diff) {
  std::printf("%s: %llu of %llu bytes differ, max error %d\n", what,
              static_cast<unsigned long long>(diff.bad),
              static_cast<unsigned long long>(diff.bytes), diff.max);
  TW_CHECK(diff.bad == 0 && diff.max == 0);
}

// ---- The cases. ----

void run_sequence(uint32_t engine, uint32_t format, uint32_t width, uint32_t height,
                  Expected expected, const char* what) {
  Host host;
  Diff diff;
  {
    Client c(host, engine, format, width, height, expected);
    uint64_t id = 0;
    for (uint64_t seed = 1; seed <= 4; ++seed) {  // random
      c.step(id++, random_image(format, width, height, seed), diff, seed % 2 == 0 ? 2 : 1);
    }
    for (uint64_t seed = 1; seed <= 4; ++seed) {  // only 0 and 255: every pair of extremes
      c.step(id++, random_image(format, width, height, 100 + seed, true), diff);
    }
    TW_CHECK(c.close());
  }
  report(what, diff);
  TW_CHECK(host.errors() == 0);
}

void test_hold(uint32_t format) {
  run_sequence(TW_ENGINE_HOLD, format, 66, 34, hold_on_cpu, "hold 66x34");
  run_sequence(TW_ENGINE_HOLD, format, 320, 180, hold_on_cpu, "hold 320x180");
}

void test_blend(uint32_t format, uint32_t width, uint32_t height) {
  char what[64];
  std::snprintf(what, sizeof(what), "blend %s %ux%u", format == TW_FORMAT_NV12 ? "nv12" : "rgba8",
                width, height);
  run_sequence(TW_ENGINE_BLEND, format, width, height, blend_on_cpu, what);
}

// Every pair of bytes, in every component, and a check that the check can fail.
void test_all_pairs(uint32_t format) {
  const uint32_t size = format == TW_FORMAT_NV12 ? 512 : 256;
  Host host;
  Diff diff;
  Image a = make_image(format, size, size);
  Image b = make_image(format, size, size);
  fill_pairs(a, b);
  {
    Client c(host, TW_ENGINE_BLEND, format, size, size, blend_on_cpu);
    c.step(0, a, diff);
    c.step(1, b, diff);
    TW_CHECK(c.close());
  }
  report(format == TW_FORMAT_NV12 ? "all pairs nv12" : "all pairs rgba8", diff);
  // The comparison sees a difference of one level.
  Image off = blend_on_cpu(a, b);
  off.planes[plane_count(format) - 1][7] ^= 1;
  Diff seen;
  compare(blend_on_cpu(a, b), off, seen);
  TW_CHECK(seen.bad == 1 && seen.max == 1);
  TW_CHECK(host.errors() == 0);
}

// Many pairs, so that the four inputs and the three outputs are used in many combinations, with
// outputs kept for different numbers of pairs.
void test_rotation(uint32_t format) {
  Host host;
  Diff diff;
  {
    Client c(host, TW_ENGINE_BLEND, format, 64, 48, blend_on_cpu);
    for (uint64_t id = 0; id < 60; ++id) {
      c.step(id, random_image(format, 64, 48, 1000 + id), diff, id % 3 == 0 ? 2 : 1);
    }
    TW_CHECK(c.close());
  }
  report(format == TW_FORMAT_NV12 ? "rotation nv12" : "rotation rgba8", diff);
  TW_CHECK(host.errors() == 0);
}

void test_two_sessions() {
  Host host;
  Diff diff_hold, diff_blend;
  {
    Client hold(host, TW_ENGINE_HOLD, TW_FORMAT_NV12, 64, 64, hold_on_cpu);
    Client blend(host, TW_ENGINE_BLEND, TW_FORMAT_RGBA8, 66, 34, blend_on_cpu);
    for (uint64_t id = 0; id < 12; ++id) {
      hold.step(id, random_image(TW_FORMAT_NV12, 64, 64, 50 + id), diff_hold);
      blend.step(id, random_image(TW_FORMAT_RGBA8, 66, 34, 80 + id), diff_blend);
    }
    TW_CHECK(blend.close());  // one closes while the other goes on
    hold.step(12, random_image(TW_FORMAT_NV12, 64, 64, 99), diff_hold);
    TW_CHECK(hold.close());
  }
  report("two sessions, hold", diff_hold);
  report("two sessions, blend", diff_blend);
  TW_CHECK(host.errors() == 0);
}

void test_open() {
  Host host;
  tw_setup s = {};
  s.size = sizeof(s);
  s.width = 64;
  s.height = 64;
  s.format = TW_FORMAT_RGBA8;
  s.color = TW_COLOR_SDR_BT709;
  s.device = host.device.Get();
  s.interval_ns = kInterval;
  s.delay_ns = kDelay;
  for (const uint32_t format : {TW_FORMAT_RGBA8, TW_FORMAT_NV12}) {
    s.format = format;
    for (const uint32_t engine : {TW_ENGINE_HOLD, TW_ENGINE_BLEND}) {
      s.engine = engine;
      tw_session* session = nullptr;
      TW_CHECK(tw_open(&s, &session) == TW_OK && session != nullptr);
      TW_CHECK(tw_close(session) == TW_OK);
    }
    for (const uint32_t engine : {TW_ENGINE_AMF, TW_ENGINE_FLOW, TW_ENGINE_NEURAL}) {
      if (engine == TW_ENGINE_AMF && g_hardware) continue;  // amf_alignment_test
      s.engine = engine;
      tw_session* session = reinterpret_cast<tw_session*>(1);
      TW_CHECK(tw_open(&s, &session) == TW_UNSUPPORTED);
      TW_CHECK(session == nullptr);
    }
  }
  s.engine = TW_ENGINE_BLEND;
  s.color = TW_COLOR_HDR10;
  tw_session* session = reinterpret_cast<tw_session*>(1);
  TW_CHECK(tw_open(&s, &session) == TW_UNSUPPORTED && session == nullptr);
  s.color = TW_COLOR_SDR_BT709;
  s.width = 0;
  TW_CHECK(tw_open(&s, &session) == TW_BAD_ARGUMENT && session == nullptr);

  // A shader the device refuses: an error, not a crash, and nothing left over.
  s.width = 64;
  const uint8_t garbage[] = {1, 2, 3, 4, 5, 6, 7, 8};
  for (const uint32_t format : {TW_FORMAT_RGBA8, TW_FORMAT_NV12}) {
    s.format = format;
    std::unique_ptr<tw::Engine> engine;
    const tw_status status = tw::make_blend_engine(s, garbage, sizeof(garbage), engine);
    TW_CHECK(status == TW_FAILED && engine == nullptr);
  }
  std::puts("errors are expected here:");
  TW_CHECK(host.errors() > 0);  // the debug layer is right to complain about the garbage
  TW_CHECK(host.errors() == 0);
}

// The instrument check: the debug layer must see a wrong resource state, or the zero errors of the
// other cases would mean nothing.
void test_debug_layer() {
  Host host;
  if (g_hardware || !host.debug_layer()) return;  // wrong on purpose: not for a real GPU
  ComPtr<ID3D12Resource> tex = host.make_texture(64, 64, TW_FORMAT_RGBA8);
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
  ComPtr<ID3D12Fence> done;
  must(host.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "CreateFence");
  must(queue->Signal(done.Get(), 1), "Signal");
  TW_CHECK(wait(done.Get(), 1));
  std::puts("errors are expected here:");
  TW_CHECK(host.errors() > 0);
}

// 3840x2160, once per format: hold and blend, random content.
void test_uhd(uint32_t format) {
  Host host;
  Diff hold, blend;
  {
    Client c(host, TW_ENGINE_HOLD, format, 3840, 2160, hold_on_cpu);
    for (uint64_t id = 0; id < 3; ++id) c.step(id, random_image(format, 3840, 2160, 7 + id), hold);
    TW_CHECK(c.close());
  }
  {
    Client c(host, TW_ENGINE_BLEND, format, 3840, 2160, blend_on_cpu);
    for (uint64_t id = 0; id < 3; ++id) c.step(id, random_image(format, 3840, 2160, 7 + id), blend);
    TW_CHECK(c.close());
  }
  report(format == TW_FORMAT_NV12 ? "uhd hold nv12" : "uhd hold rgba8", hold);
  report(format == TW_FORMAT_NV12 ? "uhd blend nv12" : "uhd blend rgba8", blend);
  TW_CHECK(host.errors() == 0);
}

void print_times(const char* what, std::vector<double> ms) {
  if (ms.empty()) return;
  std::sort(ms.begin(), ms.end());
  // Nearest rank.
  const auto at = [&](size_t percent) { return ms[(ms.size() * percent + 99) / 100 - 1]; };
  std::printf("%s: n=%zu p50=%.4f p95=%.4f p99=%.4f max=%.4f ms\n", what, ms.size(), at(50),
              at(95), at(99), ms.back());
}

// 300 pairs of 4K blend at 30 per second, no debug layer. A rough number: the real timing tool
// comes later, and other programs may be using the GPU.
void test_pace(uint32_t format) {
  constexpr int kPairs = 300;
  constexpr double kPeriodMs = 1000.0 / 30;
  Host host(false);
  tw_setup s = {};
  s.size = sizeof(s);
  s.width = 3840;
  s.height = 2160;
  s.format = format;
  s.color = TW_COLOR_SDR_BT709;
  s.engine = TW_ENGINE_BLEND;
  s.device = host.device.Get();
  s.interval_ns = static_cast<int64_t>(kPeriodMs * 1e6);
  s.delay_ns = 100 * kMs;
  tw_session* session = nullptr;
  must(tw_open(&s, &session) == TW_OK ? S_OK : E_FAIL, "tw_open");
  std::vector<ComPtr<ID3D12Resource>> inputs;
  std::vector<Image> images;
  for (uint64_t i = 0; i < 2; ++i) {
    images.push_back(random_image(format, s.width, s.height, 31 + i));
    inputs.push_back(host.make_texture(s.width, s.height, format));
    host.write(inputs.back().Get(), images.back());
  }
  const Image want = blend_on_cpu(images[0], images[1]);
  std::vector<double> ready_ms;
  const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  const double origin = now_ms();
  int delivered = 0;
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
    const tw_status fed = tw_feed(session, &p, &r);
    TW_CHECK(fed == TW_OK);
    if (fed != TW_OK) break;
    const uint64_t done = r.value + (i > 0 ? 1 : 0);
    if (r.fence->GetCompletedValue() < done) {
      must(r.fence->SetEventOnCompletion(done, event), "SetEventOnCompletion");
      if (WaitForSingleObject(event, 2000) != WAIT_OBJECT_0) {
        TW_CHECK(!"the pair did not finish");
        break;
      }
    }
    if (i > 0) ready_ms.push_back(now_ms() - start);
    tw_tween t = {};
    t.size = sizeof(t);
    const tw_status taken = tw_take(session, static_cast<int64_t>((now_ms() - origin) * 1e6), &t);
    TW_CHECK(taken == (i == 0 ? TW_HOLD : TW_OK));
    if (taken == TW_OK) {
      ++delivered;
      // The output of picture i is the blend of the two textures, in either order.
      if (i == 1 || i == kPairs) {
        Diff diff;
        compare(host.read(t.texture, format, s.width, s.height), want, diff);
        TW_CHECK(diff.bad == 0);
      }
      TW_CHECK(tw_give_back(session, &t, nullptr, 0) == TW_OK);
    }
  }
  tw_stats stats = {};
  stats.size = sizeof(stats);
  TW_CHECK(tw_stats_read(session, &stats) == TW_OK);
  std::printf("%s: %d tweens of %d pairs in %.2f s; late %llu, busy %llu\n",
              format == TW_FORMAT_NV12 ? "nv12" : "rgba8", delivered, kPairs,
              (now_ms() - origin) / 1000, static_cast<unsigned long long>(stats.holds[TW_REASON_LATE]),
              static_cast<unsigned long long>(stats.holds[TW_REASON_BUSY]));
  print_times("feed to ready", ready_ms);
  TW_CHECK(tw_close(session) == TW_OK);
}

struct Case {
  std::string_view name;
  void (*run)();
};
constexpr Case kCases[] = {
    {"debug_layer", test_debug_layer},
    {"open", test_open},
    {"hold_rgba8", [] { test_hold(TW_FORMAT_RGBA8); }},
    {"hold_nv12", [] { test_hold(TW_FORMAT_NV12); }},
    {"blend_rgba8_64x64", [] { test_blend(TW_FORMAT_RGBA8, 64, 64); }},
    {"blend_rgba8_66x34", [] { test_blend(TW_FORMAT_RGBA8, 66, 34); }},
    {"blend_rgba8_33x17", [] { test_blend(TW_FORMAT_RGBA8, 33, 17); }},
    {"blend_rgba8_320x180", [] { test_blend(TW_FORMAT_RGBA8, 320, 180); }},
    {"blend_rgba8_1919x1079", [] { test_blend(TW_FORMAT_RGBA8, 1919, 1079); }},
    {"blend_nv12_64x64", [] { test_blend(TW_FORMAT_NV12, 64, 64); }},
    {"blend_nv12_66x34", [] { test_blend(TW_FORMAT_NV12, 66, 34); }},
    {"blend_nv12_320x180", [] { test_blend(TW_FORMAT_NV12, 320, 180); }},
    {"all_pairs_rgba8", [] { test_all_pairs(TW_FORMAT_RGBA8); }},
    {"all_pairs_nv12", [] { test_all_pairs(TW_FORMAT_NV12); }},
    {"rotation_rgba8", [] { test_rotation(TW_FORMAT_RGBA8); }},
    {"rotation_nv12", [] { test_rotation(TW_FORMAT_NV12); }},
    {"two_sessions", test_two_sessions},
    {"uhd_rgba8", [] { test_uhd(TW_FORMAT_RGBA8); }},
    {"uhd_nv12", [] { test_uhd(TW_FORMAT_NV12); }},
    {"pace_rgba8", [] { test_pace(TW_FORMAT_RGBA8); }},
    {"pace_nv12", [] { test_pace(TW_FORMAT_NV12); }},
};

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string_view name = argc > 1 ? argv[1] : "";
  g_hardware = argc == 4 && std::string_view(argv[2]) == "--adapter" &&
               std::string_view(argv[3]) == "hardware";
  if (argc != 2 && !g_hardware) {
    std::fputs("usage: engines_gpu_test <case> [--adapter hardware]\n", stderr);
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
    // Not a plain return: after a failure, GPU objects may still be in use.
    std::fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(TW_CHECK_RESULT()));
  }
  std::fputs("unknown case\n", stderr);
  return 2;
}
