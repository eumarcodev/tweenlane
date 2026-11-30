#include "bench_gpu.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "git_commit.h"  // generated at build time
#include "core/session.h"
#include "engines/factory.h"
#include "win_process.h"

namespace tw::bench {

void throw_failure(const std::string& what, ID3D12Device* device) {
  const HRESULT reason = device != nullptr ? device->GetDeviceRemovedReason() : S_OK;
  if (FAILED(reason)) {
    char text[64];
    std::snprintf(text, sizeof(text), ": device removed, reason 0x%08lx",
                  static_cast<unsigned long>(reason));
    throw ExitError(kExitDeviceLost, what + text);
  }
  throw ExitError(kExitFailed, what);
}

void must(HRESULT hr, const char* what, ID3D12Device* device) {
  if (SUCCEEDED(hr)) return;
  char text[160];
  std::snprintf(text, sizeof(text), "%s failed: 0x%08lx", what, static_cast<unsigned long>(hr));
  throw_failure(text, device);
}

void must(tw_status status, const char* what, ID3D12Device* device) {
  if (status == TW_OK) return;
  throw_failure(std::string(what) + " returned " + std::to_string(status), device);
}

int64_t qpc() {
  LARGE_INTEGER ticks;
  QueryPerformanceCounter(&ticks);
  return ticks.QuadPart;
}

int64_t qpc_ns(int64_t ticks) {
  static const int64_t frequency = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f.QuadPart;
  }();
  return ticks / frequency * 1'000'000'000 + ticks % frequency * 1'000'000'000 / frequency;
}

void wait_fence(ID3D12Device* device, ID3D12Fence* fence, uint64_t value,
                const std::function<void()>& beat) {
  for (int i = 0; fence->GetCompletedValue() < value; ++i) {
    if (i == 100) throw_failure("the GPU did not finish in 10 s", device);
    const Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) throw_failure("CreateEvent failed", device);
    must(fence->SetEventOnCompletion(value, event.get()), "SetEventOnCompletion", device);
    WaitForSingleObject(event.get(), 100);
    if (beat) beat();
  }
  // A removed device says that every value was reached.
  must(device->GetDeviceRemovedReason(), "waiting for the GPU", device);
}

void require_gpu_allowed() {
  if (!gpu_allowed()) throw ExitError(kExitGpuNotAllowed, "no hardware GPU allowed");
}

Gpu::Gpu(bool warp) {
  if (!warp) require_gpu_allowed();  // before anything else
  ComPtr<IDXGIFactory6> factory;
  must(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
  if (warp) {
    must(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)), "EnumWarpAdapter");
  } else {
    must(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                             IID_PPV_ARGS(&adapter)),
         "EnumAdapterByGpuPreference");
  }
  DXGI_ADAPTER_DESC1 desc = {};
  must(adapter->GetDesc1(&desc), "GetDesc1");
  if (((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) != warp) {
    throw ExitError(kExitFailed, "there is no adapter of the kind asked for");
  }
  luid = desc.AdapterLuid;
  name = wide_to_utf8(desc.Description).value_or("?");
  LARGE_INTEGER version = {};
  driver = "unknown";
  if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version))) {
    const DWORD high = static_cast<DWORD>(version.HighPart);
    driver = std::to_string(HIWORD(high)) + "." + std::to_string(LOWORD(high)) + "." +
             std::to_string(HIWORD(version.LowPart)) + "." +
             std::to_string(LOWORD(version.LowPart));
  }
  must(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)),
       "D3D12CreateDevice");
  D3D12_COMMAND_QUEUE_DESC queue = {};
  queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  must(device->CreateCommandQueue(&queue, IID_PPV_ARGS(&queue_)), "CreateCommandQueue");
  must(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
  must(device->CreateCommandAllocator(queue.Type, IID_PPV_ARGS(&allocator_)),
       "CreateCommandAllocator");
  must(device->CreateCommandList(0, queue.Type, allocator_.Get(), nullptr, IID_PPV_ARGS(&list_)),
       "CreateCommandList");
  must(list_->Close(), "Close");
}

DXGI_QUERY_VIDEO_MEMORY_INFO Gpu::memory() const {
  DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
  must(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info),
       "QueryVideoMemoryInfo", device.Get());
  return info;
}

ComPtr<ID3D12Resource> Gpu::make_texture(uint32_t width, uint32_t height, uint32_t format) const {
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
                                       D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&out)),
       "CreateCommittedResource", device.Get());
  return out;
}

ComPtr<ID3D12Resource> Gpu::make_buffer(uint64_t size, D3D12_HEAP_TYPE type) const {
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
       "CreateCommittedResource (buffer)", device.Get());
  return out;
}

void Gpu::upload(ID3D12Resource* texture, const uint8_t* packed) {
  copy(texture, const_cast<uint8_t*>(packed), true);
}

void Gpu::download(ID3D12Resource* texture, uint8_t* packed) { copy(texture, packed, false); }

void Gpu::copy(ID3D12Resource* texture, uint8_t* packed, bool to_texture) {
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  const UINT planes = desc.Format == DXGI_FORMAT_NV12 ? 2u : 1u;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[2] = {};
  UINT rows[2] = {};
  UINT64 row_bytes[2] = {};
  UINT64 total = 0;
  device->GetCopyableFootprints(&desc, 0, planes, 0, footprints, rows, row_bytes, &total);

  ComPtr<ID3D12Resource>& buffer = buffers_[to_texture];
  if (buffer_sizes_[to_texture] < total) {
    buffer = make_buffer(total, to_texture ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK);
    buffer_sizes_[to_texture] = total;
  }
  const auto transfer_rows = [&] {
    uint8_t* mapped = nullptr;
    const D3D12_RANGE nothing = {0, 0};
    must(buffer->Map(0, to_texture ? &nothing : nullptr, reinterpret_cast<void**>(&mapped)), "Map",
         device.Get());
    uint8_t* row = packed;
    for (UINT plane = 0; plane < planes; ++plane) {
      for (UINT y = 0; y < rows[plane]; ++y) {
        uint8_t* other = mapped + footprints[plane].Offset +
                         static_cast<size_t>(y) * footprints[plane].Footprint.RowPitch;
        std::memcpy(to_texture ? other : row, to_texture ? row : other,
                    static_cast<size_t>(row_bytes[plane]));
        row += row_bytes[plane];
      }
    }
    buffer->Unmap(0, to_texture ? nullptr : &nothing);
  };
  if (to_texture) transfer_rows();

  must(allocator_->Reset(), "Reset", device.Get());
  must(list_->Reset(allocator_.Get(), nullptr), "Reset", device.Get());
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {
      texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
      to_texture ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE};
  list_->ResourceBarrier(1, &barrier);
  for (UINT plane = 0; plane < planes; ++plane) {
    D3D12_TEXTURE_COPY_LOCATION image = {};
    image.pResource = texture;
    image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    image.SubresourceIndex = plane;
    D3D12_TEXTURE_COPY_LOCATION bytes = {};
    bytes.pResource = buffer.Get();
    bytes.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    bytes.PlacedFootprint = footprints[plane];
    list_->CopyTextureRegion(to_texture ? &image : &bytes, 0, 0, 0, to_texture ? &bytes : &image,
                             nullptr);
  }
  std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  list_->ResourceBarrier(1, &barrier);
  must(list_->Close(), "Close", device.Get());
  ID3D12CommandList* lists[] = {list_.Get()};
  queue_->ExecuteCommandLists(1, lists);
  must(queue_->Signal(fence.Get(), ++fence_value), "Signal", device.Get());
  wait_fence(device.Get(), fence.Get(), fence_value, beat);
  if (!to_texture) transfer_rows();
}

namespace {
constexpr const char* kEngines[] = {"", "hold", "blend", "amf", "flow", "neural"};
constexpr const char* kReasons[] = {"none", "first", "discontinuity", "gap",
                                    "busy", "late",  "engine"};
static_assert(std::size(kReasons) == TW_REASON_COUNT);
}  // namespace

std::optional<tw_engine> parse_engine(std::wstring_view name) {
  const std::string text = wide_to_utf8(name).value_or("");
  for (int e = TW_ENGINE_HOLD; e <= TW_ENGINE_NEURAL; ++e) {
    if (text == kEngines[e]) return static_cast<tw_engine>(e);
  }
  return std::nullopt;
}

const char* engine_name(tw_engine engine) { return kEngines[engine]; }
const char* reason_name(uint32_t reason) {
  return reason < TW_REASON_COUNT ? kReasons[reason] : "unknown";
}

void open_session(const tw_setup& setup, const RunOptions& options, tw_session** session) {
  std::unique_ptr<tw::Engine> engine;
  must(tw::make_engine(setup, engine, options.amf), "the engine cannot be opened", setup.device);
  must(tw::open_session(&setup, std::move(engine), session), "open_session", setup.device);
}

void write_engine_options(Json& json, const RunOptions& options) {
  json.key("engine_options").open();
  if (options.engine == TW_ENGINE_AMF) {
    json.field("profile", options.amf.high ? "high" : "super");
    json.field("fallback", options.amf.fallback).field("future_frame", false);
    json.field("mv_search", "native").field("runtime", tw::amf_version());
  }
  json.close();
}

const char* git_commit() { return TW_GIT_COMMIT; }

void write_origin(Json& json, const Gpu& gpu, const RunOptions& options) {
  json.field("adapter", gpu.name).field("driver", gpu.driver);
  json.key("guard_log");
  if (options.guard_log.empty()) {
    json.null();
  } else {
    json.value(file_name(options.guard_log));
  }
  json.field("git_commit", git_commit());
}

}  // namespace tw::bench
