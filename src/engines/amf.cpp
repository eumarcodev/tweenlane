#include "amf.h"

#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <mutex>
#include <utility>

#include <components/FRC.h>
#include <core/Factory.h>

#include "frc.h"
#include "frc_trace.h"

using Microsoft::WRL::ComPtr;

namespace tw {
namespace {

constexpr UINT kAmdVendor = 0x1002;

// The runtime of the process. One for all the sessions, and never let go: what an engine leaked, or a
// thread of the runtime, may still run code of the DLL.
class Runtime {
 public:
  tw_status load(const wchar_t* name) {
    const HMODULE dll = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dll == nullptr) return TW_UNSUPPORTED;
    const auto query = reinterpret_cast<AMFQueryVersion_Fn>(
        reinterpret_cast<void*>(GetProcAddress(dll, AMF_QUERY_VERSION_FUNCTION_NAME)));
    const auto init = reinterpret_cast<AMFInit_Fn>(
        reinterpret_cast<void*>(GetProcAddress(dll, AMF_INIT_FUNCTION_NAME)));
    if (query == nullptr || init == nullptr || query(&version) != AMF_OK ||
        version < AMF_FULL_VERSION) {
      FreeLibrary(dll);  // nothing in it was started
      return TW_UNSUPPORTED;
    }
    return init(AMF_FULL_VERSION, &factory) == AMF_OK && factory != nullptr ? TW_OK
                                                                            : TW_UNSUPPORTED;
  }

  static tw_status get(const Runtime*& out) {
    const std::lock_guard<std::mutex> lock(mutex());
    if (current() == nullptr) {
      auto runtime = std::make_unique<Runtime>();
      const tw_status status = runtime->load(AMF_DLL_NAME);
      if (status != TW_OK) return status;
      current() = runtime.release();
    }
    out = current();
    return TW_OK;
  }

  static amf_uint64 last_loaded() {
    const std::lock_guard<std::mutex> lock(mutex());
    return current() != nullptr ? current()->version : 0;
  }

  amf::AMFFactory* factory = nullptr;  // owned by the runtime
  amf_uint64 version = 0;

 private:
  static std::mutex& mutex() {
    static std::mutex m;
    return m;
  }
  static const Runtime*& current() {
    static const Runtime* r = nullptr;
    return r;
  }
};

class AmfSurface : public FrcSurface {
 public:
  explicit AmfSurface(amf::AMFSurfacePtr surface) : surface_(std::move(surface)) {}
  ID3D12Resource* texture() const override {
    return static_cast<ID3D12Resource*>(surface_->GetPlaneAt(0)->GetNative());
  }
  unsigned long references() const override {
    surface_->Acquire();
    return static_cast<unsigned long>(surface_->Release());  // without the reference above
  }

 private:
  mutable amf::AMFSurfacePtr surface_;
};

// One thread at a time, like the session. Nothing here waits for the GPU (AMF may, inside).
class AmfComponent : public FrcComponent {
 public:
  AmfComponent(const tw_setup& setup, const AmfOptions& options)
      : device_(setup.device),
        width_(static_cast<amf_int32>(setup.width)),
        height_(static_cast<amf_int32>(setup.height)),
        format_(setup.format == TW_FORMAT_NV12 ? amf::AMF_SURFACE_NV12 : amf::AMF_SURFACE_RGBA),
        dxgi_format_(setup.format == TW_FORMAT_NV12 ? DXGI_FORMAT_NV12
                                                    : DXGI_FORMAT_R8G8B8A8_UNORM),
        options_(options) {}

  // In this order. Never called with work on the GPU: see FrcEngine.
  ~AmfComponent() override {
    component_ = nullptr;
    if (context_ != nullptr) context_->Terminate();
    context2_ = nullptr;
    context_ = nullptr;
  }

  tw_status create() override {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc = {};
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumAdapterByLuid(device_->GetAdapterLuid(), IID_PPV_ARGS(&adapter))) ||
        FAILED(adapter->GetDesc(&desc)) || desc.VendorId != kAmdVendor) {
      return TW_UNSUPPORTED;
    }
    if (const tw_status status = Runtime::get(runtime_); status != TW_OK) return status;
    if (FAILED(device_->GetDeviceRemovedReason())) return TW_DEVICE_LOST;
    AMF_RESULT r = create_component();
    if (r == AMF_OK) r = init();
    if (r == AMF_OK) return TW_OK;
    if (FAILED(device_->GetDeviceRemovedReason())) return TW_DEVICE_LOST;
    return r == AMF_OUT_OF_MEMORY ? TW_NO_MEMORY : TW_UNSUPPORTED;
  }

  FrcStatus submit(ID3D12Resource* texture, std::unique_ptr<FrcSurface>& surface) override {
    amf::AMFSurfacePtr input;
    if (context2_->CreateSurfaceFromDX12Native(texture, &input, nullptr) != AMF_OK) {
      return FrcStatus::failed;
    }
    surface = std::make_unique<AmfSurface>(input);
    input->SetPts(pts_++);  // only growing: what comes out is not matched by it
    switch (component_->SubmitInput(input)) {
      case AMF_OK: return FrcStatus::ok;
      case AMF_REPEAT:
      case AMF_NEED_MORE_INPUT: return FrcStatus::none;
      case AMF_INPUT_FULL: return FrcStatus::full;
      case AMF_EOF: return FrcStatus::eof;
      default: return FrcStatus::failed;
    }
  }

  // Exactly one call for each submit.
  FrcStatus query(std::unique_ptr<FrcSurface>& output) override {
    amf::AMFDataPtr data;
    const AMF_RESULT r = component_->QueryOutput(&data);
    if (data == nullptr) {
      if (r == AMF_EOF) return FrcStatus::eof;
      return r == AMF_OK || r == AMF_REPEAT || r == AMF_NEED_MORE_INPUT ? FrcStatus::none
                                                                       : FrcStatus::failed;
    }
    const amf::AMFSurfacePtr surface(data);
    if (surface == nullptr) return FrcStatus::failed;
    output = std::make_unique<AmfSurface>(surface);  // kept, whatever comes next
    return r == AMF_OK && usable(surface) ? FrcStatus::ok : FrcStatus::failed;
  }

  FrcStatus reinit() override {
    return component_->Terminate() == AMF_OK && init() == AMF_OK ? FrcStatus::ok
                                                                 : FrcStatus::failed;
  }

  void terminate() override { component_->Terminate(); }

 private:
  AMF_RESULT create_component() {
    AMF_RESULT r = runtime_->factory->CreateContext(&context_);
    if (r != AMF_OK) return r;
    const amf::AMFContext2Ptr context2(context_);
    if (context2 == nullptr) return AMF_NOT_SUPPORTED;
    context2_ = context2;
    if (r = context2->InitDX12(device_.Get()); r != AMF_OK) return r;
    return runtime_->factory->CreateComponent(context_, AMFFRC, &component_);
  }

  AMF_RESULT init() {
    AMF_RESULT r = AMF_OK;
    for (const Number& p : numbers_) {
      if (r = component_->SetProperty(p.name, p.value); r != AMF_OK) return r;
    }
    for (const Flag& p : flags_) {
      if (r = component_->SetProperty(p.name, p.value); r != AMF_OK) return r;
    }
    // The size of the output cannot be set before Init, which makes it that of the input.
    if (r = component_->Init(format_, width_, height_); r != AMF_OK) return r;
    if (properties_as_set()) return AMF_OK;
    if (SUCCEEDED(device_->GetDeviceRemovedReason())) component_->Terminate();
    return AMF_NOT_SUPPORTED;
  }

  // Every property is set, because the document and the header disagree on the defaults, and read
  // back, because a refused value may not be reported.
  struct Number {
    const wchar_t* name;
    amf_int64 value;
  };
  struct Flag {
    const wchar_t* name;
    bool value;
  };

  bool properties_as_set() const {
    for (const Number& p : numbers_) {
      amf::AMFVariant v;
      if (component_->GetProperty(p.name, &v) != AMF_OK || v.type != amf::AMF_VARIANT_INT64 ||
          v.int64Value != p.value) {
        return false;
      }
    }
    for (const Flag& p : flags_) {
      amf::AMFVariant v;
      if (component_->GetProperty(p.name, &v) != AMF_OK || v.type != amf::AMF_VARIANT_BOOL ||
          v.boolValue != p.value) {
        return false;
      }
    }
    amf::AMFVariant size;
    return component_->GetProperty(AMF_FRC_OUTPUT_SIZE, &size) == AMF_OK &&
           size.type == amf::AMF_VARIANT_SIZE && size.sizeValue.width == width_ &&
           size.sizeValue.height == height_;
  }

  // The component gives exactly what it was asked for: a D3D12 texture like the pictures.
  bool usable(const amf::AMFSurfacePtr& surface) const {
    if (surface->GetMemoryType() != amf::AMF_MEMORY_DX12 || surface->GetFormat() != format_ ||
        surface->GetPlanesCount() == 0) {
      return false;
    }
    auto* texture = static_cast<ID3D12Resource*>(surface->GetPlaneAt(0)->GetNative());
    if (texture == nullptr) return false;
    const D3D12_RESOURCE_DESC desc = texture->GetDesc();
    return desc.Format == dxgi_format_ && desc.Width == static_cast<UINT64>(width_) &&
           desc.Height == static_cast<UINT>(height_);
  }

  ComPtr<ID3D12Device> device_;
  const amf_int32 width_;
  const amf_int32 height_;
  const amf::AMF_SURFACE_FORMAT format_;
  const DXGI_FORMAT dxgi_format_;
  const AmfOptions options_;
  const Number numbers_[4] = {
      {AMF_FRC_ENGINE_TYPE, FRC_ENGINE_DX12},
      {AMF_FRC_MODE, FRC_ONLY_INTERPOLATED},
      {AMF_FRC_PROFILE, options_.high ? FRC_PROFILE_HIGH : FRC_PROFILE_SUPER},
      {AMF_FRC_MV_SEARCH_MODE, FRC_MV_SEARCH_NATIVE}};
  const Flag flags_[3] = {{AMF_FRC_ENABLE_FALLBACK, options_.fallback},
                          {AMF_FRC_INDICATOR, false},
                          {AMF_FRC_USE_FUTURE_FRAME, false}};
  const Runtime* runtime_ = nullptr;
  amf::AMFContextPtr context_;
  amf::AMFContext2Ptr context2_;
  amf::AMFComponentPtr component_;
  amf_pts pts_ = 0;
};

}  // namespace

tw_status make_amf_engine(const tw_setup& setup, const AmfOptions& options,
                          std::unique_ptr<Engine>& out) {
  return make_frc_engine(
      setup, trace_frc(std::make_unique<AmfComponent>(setup, options), options.trace), out);
}

std::string amf_version() {
  const amf_uint64 v = Runtime::last_loaded();
  if (v == 0) return {};
  return std::to_string(AMF_GET_MAJOR_VERSION(v)) + "." + std::to_string(AMF_GET_MINOR_VERSION(v)) +
         "." + std::to_string(AMF_GET_SUBMINOR_VERSION(v)) + "." +
         std::to_string(AMF_GET_BUILD_VERSION(v));
}

tw_status probe_amf_runtime(const wchar_t* dll) { return Runtime().load(dll); }

}  // namespace tw
