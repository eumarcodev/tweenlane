#include "frc.h"

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <iterator>
#include <new>
#include <utility>

#include <core/D3D12AMF.h>

#include "core/copy.h"

using Microsoft::WRL::ComPtr;

namespace tw {
namespace {

// What FRC has seen, and what may come out. FRC interpolates between the last two pictures it took
// (measured; not documented). One picture is submitted per pair, its B, and only after the GPU has
// ended the one before: two FRC inputs never wait for the GPU together. There is no warm-up.
//
//   before         pair                        submitted  FRC has then   answer
//   nothing        first of a new component    B          B              hold
//   1 output       any                         B          .., B          hold (a copy of A, measured)
//   .., A (2 out)   contiguous: A is what the   B          A, B           the tween
//                  last submit took
//   .., X (2 out)   not contiguous: first pair  B          X, B           hold: the output mixes X
//                  after a cut, gap or busy                              and B, and is thrown away
//   any            nothing came out (REPEAT)   B          .., B or not   hold, next pair as after a cut
//   any            refused (INPUT_FULL)        -          as before      hold, next pair as after a cut;
//                                                                        after kInputs in a row, a reinit
//   any            EOF                         B          unknown        hold; reinit before the next one
//   any            GPU not done, or no texture -          as before      hold, next pair as after a cut
//                  is free
//
// A repeat never gets here, and a late tween is still an output that came out: nothing changes.
//
// The GPU never reads a texture of the session, or of the host, for FRC: B is copied first into one
// of kInputs textures of this engine. AMD does not document when FRC is done with an input. ASSUMED: an
// input is in use until the output of a LATER submit has passed its fence, and for as long as the
// component has a reference to its surface.
constexpr size_t kInputs = 4;
static_assert(kInputs + 1 <= std::size(ExternalResult{}.waits));
constexpr int kTrustedFrom = 3;  // the first output of a component that is not a copy
constexpr int kMaxReinits = 3;   // each one blocks the caller for tens of ms
constexpr int kMeasuredPairs = 4;

struct Use {
  ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;
  // Also true after the device was removed: its fences then say UINT64_MAX.
  bool passed() const { return fence == nullptr || fence->GetCompletedValue() >= value; }
};

// AMF's protocol for D3D12 (core/D3D12AMF.h, and SwapChainDX12 in the samples of AMD): private data on
// the resource names its state and a fence, and private data on the fence the last value to wait for.
// Whoever uses the resource waits for that value on the GPU, and after its work writes, and signals,
// that value plus one. So a fence of the session cannot be given to AMF.
//
// NOT SETTLED by the public header: whether FRC follows this for each input, and when it writes the new
// value (in SubmitInput, in QueryOutput, or after both). The values are read after both calls, and read
// again before anything is submitted, reused or freed, so a value that comes late still protects the
// objects. The limit: the session waits for the values known when process() ends. If FRC raised that of
// the OUTPUT later than that, the session could copy the output before it is complete.
bool get_use(ID3D12Resource* resource, Use& use) {
  ComPtr<IUnknown> unknown;
  UINT size = sizeof(IUnknown*);
  if (FAILED(resource->GetPrivateData(AMFFenceGUID, &size, unknown.GetAddressOf())) ||
      unknown == nullptr || FAILED(unknown.As(&use.fence))) {
    return false;
  }
  size = sizeof(use.value);
  return SUCCEEDED(use.fence->GetPrivateData(AMFFenceValueGUID, &size, &use.value)) &&
         size == sizeof(use.value);
}

// False also for a state that a compute queue cannot leave.
bool get_state(ID3D12Resource* resource, D3D12_RESOURCE_STATES& state) {
  UINT value = 0;
  UINT size = sizeof(value);
  if (FAILED(resource->GetPrivateData(AMFResourceStateGUID, &size, &value)) ||
      size != sizeof(value)) {
    return false;
  }
  state = static_cast<D3D12_RESOURCE_STATES>(value);
  constexpr UINT kCompute =
      D3D12_RESOURCE_STATE_UNORDERED_ACCESS | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
      D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_COPY_SOURCE;
  return (value & ~kCompute) == 0;
}

struct Input {
  ComPtr<ID3D12Resource> texture;
  ComPtr<ID3D12Fence> fence;  // the one AMF sees on the texture
  ComPtr<ID3D12CommandAllocator> allocator;
  std::unique_ptr<FrcSurface> surface;  // not null: given to the component, not yet free again
  Use use;      // the copy into it, or what the component then said about it
  Use release;  // the output of a later submit; no fence: there was none yet
};

// Everything the GPU may be using. One object, so that all of it can be leaked together.
struct Objects {
  ComPtr<ID3D12Device> device;
  std::unique_ptr<FrcComponent> component;
  ComPtr<ID3D12CommandQueue> queue;  // copies into the inputs
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> session_fence;  // the queue waits for it
  Input inputs[kInputs];
  std::unique_ptr<FrcSurface> output;  // of the last submit, also one that was thrown away
  Use output_use;

  // Reads again what the component says about everything that it may still know.
  bool refresh() {
    for (Input& input : inputs) {
      if (input.surface != nullptr && !get_use(input.texture.Get(), input.use)) return false;
    }
    return output == nullptr || get_use(output->texture(), output_use);
  }

  // Asked after idle(), because the fences of a removed device say that they passed everything.
  bool removed() const { return device != nullptr && FAILED(device->GetDeviceRemovedReason()); }

  // The GPU has ended everything that was submitted.
  bool idle() const {
    for (const Input& input : inputs) {
      if (!input.use.passed() || !input.release.passed()) return false;
    }
    return output_use.passed();
  }
};

class FrcEngine : public ExternalEngine {
 public:
  explicit FrcEngine(std::unique_ptr<FrcComponent> component) : o_(new Objects) {
    o_->component = std::move(component);
  }

  ~FrcEngine() override {
    // The session has waited for its own fence, or leaked this engine. Checked again all the same:
    // objects in use are leaked, never freed.
    //
    // So is everything after the device was removed: nothing of AMF is called on a removed device. The
    // price is a reference to the device. D3D12 devices are one per adapter in a process, so the host may
    // then not be able to create the device again in this process. To be revisited after the case `lost`
    // of amf_alignment_test was watched by a person.
    if (failed_ || !o_->refresh() || !o_->idle() || o_->removed()) {
      o_.release();
      return;
    }
    o_->output.reset();
    if (created_) o_->component->terminate();
    for (Input& input : o_->inputs) input.surface.reset();
    o_->component.reset();  // before the textures
  }

  tw_status init(const tw_setup& setup) {
    o_->device = setup.device;
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumAdapterByLuid(o_->device->GetAdapterLuid(), IID_PPV_ARGS(&adapter_)))) {
      return TW_UNSUPPORTED;
    }
    const uint64_t before = local_usage();
    if (const tw_status status = o_->component->create(); status != TW_OK) return status;
    created_ = true;
    const HRESULT hr = make_objects(setup);
    if (FAILED(hr)) {
      if (FAILED(o_->device->GetDeviceRemovedReason())) return TW_DEVICE_LOST;
      return hr == E_OUTOFMEMORY ? TW_NO_MEMORY : TW_FAILED;
    }
    add_usage(before);
    return TW_OK;
  }

  bool process(const ExternalPair& pair, ExternalResult& result) override {
    if (failed_) return false;
    const uint64_t before = measured_ < kMeasuredPairs ? local_usage() : 0;
    const bool contiguous = pair.contiguous && tail_;
    tail_ = false;
    // The session calls only when the last pair has ended, so both of these are always false. They
    // are what keeps two submits from waiting together, so they do not rest on that.
    failed_ = true;
    if (!o_->refresh()) return false;
    failed_ = false;
    if (pair.fence->GetCompletedValue() < pair.previous || !o_->idle()) return true;  // hold
    if (o_->removed()) {
      failed_ = true;
      return false;
    }
    o_->output.reset();
    o_->output_use = {};
    for (Input& input : o_->inputs) {
      if (input.surface != nullptr && input.release.fence != nullptr &&
          !input.surface->held_elsewhere()) {
        forget(input);
      }
    }
    Input* input = restart_ ? nullptr : free_input();
    if (input == nullptr) {
      restart_ = true;
      if (reinits_ == kMaxReinits) return true;  // holds from now on
      ++reinits_;
      failed_ = true;  // also if it throws
      if (o_->component->reinit() != FrcStatus::ok) return false;
      failed_ = restart_ = false;
      seen_ = 0;
      for (Input& i : o_->inputs) {
        if (i.surface != nullptr && !i.surface->held_elsewhere()) forget(i);
      }
      input = free_input();
      if (input == nullptr) {
        restart_ = true;
        return true;
      }
    }

    failed_ = true;  // until this ends well: then nothing here is ever freed
    if (!copy(pair, *input, result)) return false;
    // ASSUMED: it does not wait for the GPU on the CPU. If it waited for the fence of this input, a picture
    // that the host makes ready only after tw_feed returned would never be, and this call would not end:
    // the gated cases of amf_alignment_test would block here.
    const FrcStatus taken = o_->component->submit(input->texture.Get(), input->surface);
    if (taken == FrcStatus::failed || input->surface == nullptr) return false;
    FrcStatus given = taken;
    if (taken == FrcStatus::ok) given = o_->component->query(o_->output);
    if (given == FrcStatus::failed || (given == FrcStatus::ok) != (o_->output != nullptr)) {
      return false;
    }
    // Read after both calls: by then the component has said which value ends its work. Of every input
    // it may still know, because it raises that of an older one which it reads again as history.
    size_t older = 2;
    for (Input& i : o_->inputs) {
      if (i.surface == nullptr) continue;
      if (!get_use(i.texture.Get(), i.use)) return false;
      result.waits[&i == input ? 0 : older++] = {i.use.fence.Get(), i.use.value};
    }
    if (given == FrcStatus::ok) {
      ID3D12Resource* texture = o_->output->texture();
      if (!get_use(texture, o_->output_use) || !get_state(texture, result.texture_state)) {
        return false;
      }
      result.waits[1] = {o_->output_use.fence.Get(), o_->output_use.value};
      // The state of a simultaneous-access texture decays to COMMON after each use.
      if ((texture->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0) {
        result.texture_state = D3D12_RESOURCE_STATE_COMMON;
      }
      for (Input& other : o_->inputs) {
        if (&other != input && other.surface != nullptr && other.release.fence == nullptr) {
          other.release = o_->output_use;
        }
      }
      ++seen_;
      tail_ = true;
      if (contiguous && seen_ >= kTrustedFrom) result.texture = texture;
    } else if (given == FrcStatus::eof) {  // `full` needs nothing: when it lasts, the inputs run out
      restart_ = true;
    }
    failed_ = false;
    if (measured_ < kMeasuredPairs) {
      ++measured_;
      add_usage(before);
    }
    return true;
  }

  // Measured: how much the local usage of the process grew around the creation and the first pairs.
  // Anything else that the process allocated or freed meanwhile, on other threads, is in it.
  uint64_t vram_bytes() const override { return vram_bytes_; }

 private:
  HRESULT make_objects(const tw_setup& setup) {
    D3D12_COMMAND_QUEUE_DESC queue = {};
    queue.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = setup.width;
    desc.Height = setup.height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format =
        setup.format == TW_FORMAT_NV12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Device* device = o_->device.Get();
    HRESULT hr = device->CreateCommandQueue(&queue, IID_PPV_ARGS(&o_->queue));
    for (Input& i : o_->inputs) {
      const UINT state = D3D12_RESOURCE_STATE_COMMON;
      const uint64_t value = 0;
      if (SUCCEEDED(hr)) {
        hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                             D3D12_RESOURCE_STATE_COMMON, nullptr,
                                             IID_PPV_ARGS(&i.texture));
      }
      if (SUCCEEDED(hr)) {
        hr = device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&i.fence));
      }
      if (SUCCEEDED(hr)) {
        hr = device->CreateCommandAllocator(queue.Type, IID_PPV_ARGS(&i.allocator));
      }
      if (SUCCEEDED(hr)) hr = i.fence->SetPrivateData(AMFFenceValueGUID, sizeof(value), &value);
      if (SUCCEEDED(hr)) hr = i.texture->SetPrivateDataInterface(AMFFenceGUID, i.fence.Get());
      if (SUCCEEDED(hr)) hr = i.texture->SetPrivateData(AMFResourceStateGUID, sizeof(state), &state);
    }
    if (SUCCEEDED(hr)) {
      hr = device->CreateCommandList(0, queue.Type, o_->inputs[0].allocator.Get(), nullptr,
                                     IID_PPV_ARGS(&o_->list));
    }
    return SUCCEEDED(hr) ? o_->list->Close() : hr;
  }

  static void forget(Input& input) {
    input.surface.reset();
    input.release = {};
  }

  Input* free_input() {
    for (Input& input : o_->inputs) {
      if (input.surface == nullptr && input.use.passed()) return &input;
    }
    return nullptr;
  }

  // Copies B into the input, on the GPU, after it is ready, and tells AMF so.
  bool copy(const ExternalPair& pair, Input& input, ExternalResult& result) {
    Use use;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    ID3D12Resource* texture = input.texture.Get();
    // The fence is ours: the component adds to its value, and must not put another one there.
    if (!get_use(texture, use) || use.fence != input.fence || !get_state(texture, state) ||
        FAILED(input.allocator->Reset()) ||
        FAILED(o_->list->Reset(input.allocator.Get(), nullptr))) {
      return false;
    }
    const auto barrier = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES from,
                             D3D12_RESOURCE_STATES to) {
      if (from == to) return;
      D3D12_RESOURCE_BARRIER b = {};
      b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
      o_->list->ResourceBarrier(1, &b);
    };
    barrier(pair.b, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barrier(texture, state, D3D12_RESOURCE_STATE_COPY_DEST);
    record_copy(o_->list.Get(), texture, pair.b);
    barrier(pair.b, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    barrier(texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    ++use.value;
    const UINT common = D3D12_RESOURCE_STATE_COMMON;
    if (FAILED(o_->list->Close()) ||
        FAILED(texture->SetPrivateData(AMFResourceStateGUID, sizeof(common), &common)) ||
        FAILED(use.fence->SetPrivateData(AMFFenceValueGUID, sizeof(use.value), &use.value))) {
      return false;
    }
    result.submitted = true;
    o_->session_fence = pair.fence;
    if (FAILED(o_->queue->Wait(use.fence.Get(), use.value - 1)) ||
        FAILED(o_->queue->Wait(pair.fence, pair.value))) {
      return false;
    }
    ID3D12CommandList* lists[] = {o_->list.Get()};
    o_->queue->ExecuteCommandLists(1, lists);
    input.use = use;
    return SUCCEEDED(o_->queue->Signal(use.fence.Get(), use.value));
  }

  uint64_t local_usage() const {
    DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
    if (FAILED(adapter_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return 0;
    return info.CurrentUsage;
  }
  void add_usage(uint64_t before) {
    const uint64_t now = local_usage();
    if (now > before) vram_bytes_ += now - before;
  }

  std::unique_ptr<Objects> o_;
  ComPtr<IDXGIAdapter3> adapter_;
  bool created_ = false;
  bool failed_ = false;   // the GPU may be doing something that nobody can follow
  bool tail_ = false;     // the last process() gave its B to the component, and something came out
  bool restart_ = false;  // reinit() before anything else is submitted
  int seen_ = 0;          // outputs since create() or reinit(); a picture without one may not count
  int reinits_ = 0;
  int measured_ = 0;
  uint64_t vram_bytes_ = 0;
};

}  // namespace

tw_status make_frc_engine(const tw_setup& setup, std::unique_ptr<FrcComponent> component,
                          std::unique_ptr<Engine>& out) {
  out.reset();
  auto engine = std::make_unique<FrcEngine>(std::move(component));
  const tw_status status = engine->init(setup);
  if (status == TW_OK) out = std::move(engine);
  return status;
}

}  // namespace tw