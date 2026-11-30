#include "blend.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <stdexcept>
#include <utility>
#include <vector>

#include "blend_cs.h"  // tw_blend_cs: DXIL made at build time from shaders/blend.hlsl

using Microsoft::WRL::ComPtr;

namespace tw {
namespace {

constexpr UINT kGroup = 8;  // numthreads of the shader
// Descriptors are written once and never changed: the textures of a session are a small fixed set
// (4 inputs, 3 outputs), each needing at most 2 descriptors, so nothing the GPU may still be
// reading is ever overwritten. A session with more textures than this is a bug: record throws.
constexpr UINT kMaxDescriptors = 32;

enum RootParameter : UINT { kSize, kInputA, kInputB, kOutput, kRootParameters };

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  return barrier;
}

tw_status from_hresult(ID3D12Device* device, HRESULT hr) {
  if (FAILED(device->GetDeviceRemovedReason())) return TW_DEVICE_LOST;
  return hr == E_OUTOFMEMORY ? TW_NO_MEMORY : TW_FAILED;
}

class BlendEngine : public Engine {
 public:
  BlendEngine(ID3D12Device* device, uint32_t format, UINT width, UINT height)
      : device_(device), nv12_(format == TW_FORMAT_NV12), width_(width), height_(height) {}

  tw_status init(const void* shader, size_t shader_size);
  bool record(ID3D12GraphicsCommandList* list, ID3D12Resource* a, ID3D12Resource* b,
              ID3D12Resource* out) override;

 private:
  struct Known {
    ID3D12Resource* resource;
    UINT first;  // index of its first descriptor, one per plane
  };

  UINT planes() const { return nv12_ ? 2u : 1u; }
  DXGI_FORMAT view_format(UINT plane) const {
    if (!nv12_) return DXGI_FORMAT_R8G8B8A8_UINT;
    return plane == 0 ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R8G8_UINT;
  }
  bool supports_typed_store() const;
  UINT descriptors_of(ID3D12Resource* texture, bool writable, std::vector<Known>& known);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu(UINT index) const {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap_->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(index) * increment_;
    return h;
  }
  D3D12_GPU_DESCRIPTOR_HANDLE gpu(UINT index) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap_->GetGPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<UINT64>(index) * increment_;
    return h;
  }

  ComPtr<ID3D12Device> device_;
  bool nv12_;
  UINT width_;
  UINT height_;
  ComPtr<ID3D12RootSignature> root_signature_;
  ComPtr<ID3D12PipelineState> pipeline_;
  ComPtr<ID3D12DescriptorHeap> heap_;
  UINT increment_ = 0;
  UINT used_ = 0;
  std::vector<Known> readable_;  // textures that have shader resource views
  std::vector<Known> writable_;  // textures that have unordered access views
};

bool BlendEngine::supports_typed_store() const {
  for (UINT plane = 0; plane < planes(); ++plane) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
    support.Format = view_format(plane);
    if (FAILED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support,
                                            sizeof(support))) ||
        (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD) == 0 ||
        (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) {
      return false;
    }
  }
  return true;
}

tw_status BlendEngine::init(const void* shader, size_t shader_size) {
  if (!supports_typed_store()) return TW_UNSUPPORTED;

  D3D12_DESCRIPTOR_RANGE ranges[kRootParameters - 1] = {};
  ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
  ranges[0].NumDescriptors = 1;
  ranges[0].BaseShaderRegister = 0;
  ranges[1] = ranges[0];
  ranges[1].BaseShaderRegister = 1;
  ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  ranges[2].NumDescriptors = 1;
  ranges[2].BaseShaderRegister = 0;
  for (D3D12_DESCRIPTOR_RANGE& range : ranges) {
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
  }
  D3D12_ROOT_PARAMETER parameters[kRootParameters] = {};
  parameters[kSize].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[kSize].Constants = {0, 0, 2};
  for (UINT i = kInputA; i < kRootParameters; ++i) {
    parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[i].DescriptorTable = {1, &ranges[i - 1]};
  }
  D3D12_ROOT_SIGNATURE_DESC root = {};
  root.NumParameters = kRootParameters;
  root.pParameters = parameters;
  ComPtr<ID3DBlob> blob;
  ComPtr<ID3DBlob> error;
  HRESULT hr = D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
  if (SUCCEEDED(hr)) {
    hr = device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root_signature_));
  }
  if (SUCCEEDED(hr)) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root_signature_.Get();
    pso.CS = {shader, shader_size};
    hr = device_->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline_));
  }
  if (SUCCEEDED(hr)) {
    D3D12_DESCRIPTOR_HEAP_DESC heap = {};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = kMaxDescriptors;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&heap_));
  }
  if (FAILED(hr)) return from_hresult(device_.Get(), hr);
  increment_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  return TW_OK;
}

// The first descriptor of `texture`, one per plane, made the first time the texture is seen.
UINT BlendEngine::descriptors_of(ID3D12Resource* texture, bool writable,
                                 std::vector<Known>& known) {
  for (const Known& k : known) {
    if (k.resource == texture) return k.first;
  }
  if (used_ + planes() > kMaxDescriptors) throw std::runtime_error("too many textures");
  const UINT first = used_;
  used_ += planes();
  for (UINT plane = 0; plane < planes(); ++plane) {
    // A view of one plane of NV12 has its own format: R8_UINT for luma, R8G8_UINT for chroma.
    if (writable) {
      D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
      view.Format = view_format(plane);
      view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      view.Texture2D.PlaneSlice = plane;
      device_->CreateUnorderedAccessView(texture, nullptr, &view, cpu(first + plane));
    } else {
      D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
      view.Format = view_format(plane);
      view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      view.Texture2D.MipLevels = 1;
      view.Texture2D.PlaneSlice = plane;
      device_->CreateShaderResourceView(texture, &view, cpu(first + plane));
    }
  }
  known.push_back({texture, first});
  return first;
}

bool BlendEngine::record(ID3D12GraphicsCommandList* list, ID3D12Resource* a, ID3D12Resource* b,
                         ID3D12Resource* out) {
  const UINT in_a = descriptors_of(a, false, readable_);
  const UINT in_b = descriptors_of(b, false, readable_);
  const UINT target = descriptors_of(out, true, writable_);

  D3D12_RESOURCE_BARRIER to[] = {
      transition(a, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
      transition(b, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
      transition(out, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
  list->ResourceBarrier(3, to);
  ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(root_signature_.Get());
  list->SetPipelineState(pipeline_.Get());
  for (UINT plane = 0; plane < planes(); ++plane) {
    // The chroma plane of NV12 has half the texels in each direction.
    const UINT size[2] = {plane == 0 ? width_ : width_ / 2, plane == 0 ? height_ : height_ / 2};
    list->SetComputeRoot32BitConstants(kSize, 2, size, 0);
    list->SetComputeRootDescriptorTable(kInputA, gpu(in_a + plane));
    list->SetComputeRootDescriptorTable(kInputB, gpu(in_b + plane));
    list->SetComputeRootDescriptorTable(kOutput, gpu(target + plane));
    list->Dispatch((size[0] + kGroup - 1) / kGroup, (size[1] + kGroup - 1) / kGroup, 1);
  }
  for (D3D12_RESOURCE_BARRIER& barrier : to) {
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  }
  list->ResourceBarrier(3, to);
  return true;
}

}  // namespace

tw_status make_blend_engine(const tw_setup& setup, const void* shader, size_t shader_size,
                            std::unique_ptr<Engine>& out) {
  out.reset();
  auto engine = std::make_unique<BlendEngine>(setup.device, setup.format, setup.width,
                                              setup.height);
  if (const tw_status status = engine->init(shader, shader_size); status != TW_OK) return status;
  out = std::move(engine);
  return TW_OK;
}

tw_status make_blend_engine(const tw_setup& setup, std::unique_ptr<Engine>& out) {
  return make_blend_engine(setup, tw_blend_cs, sizeof(tw_blend_cs), out);
}

}  // namespace tw
