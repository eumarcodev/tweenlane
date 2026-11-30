#include "frc_trace.h"

#include <windows.h>
#include <wrl/client.h>

#include <utility>

#include <core/D3D12AMF.h>

using Microsoft::WRL::ComPtr;

namespace tw {
namespace {

FrcTextureState read(ID3D12Resource* texture) {
  FrcTextureState out;
  if (texture == nullptr) return out;
  out.texture = texture;
  UINT size = sizeof(out.state);
  if (FAILED(texture->GetPrivateData(AMFResourceStateGUID, &size, &out.state))) out.state = 0;
  ComPtr<IUnknown> unknown;
  ComPtr<ID3D12Fence> fence;
  size = sizeof(IUnknown*);
  if (FAILED(texture->GetPrivateData(AMFFenceGUID, &size, unknown.GetAddressOf())) ||
      unknown == nullptr || FAILED(unknown.As(&fence))) {
    return out;
  }
  out.fence = fence.Get();
  out.completed = fence->GetCompletedValue();
  size = sizeof(out.value);
  if (FAILED(fence->GetPrivateData(AMFFenceValueGUID, &size, &out.value))) out.value = 0;
  return out;
}

template <typename F>
FrcStatus timed(int64_t& ns, F&& call) {
  LARGE_INTEGER frequency, start, end;
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&start);
  const FrcStatus status = call();
  QueryPerformanceCounter(&end);
  ns = (end.QuadPart - start.QuadPart) * 1'000'000 / frequency.QuadPart * 1'000;
  return status;
}

class TracedSurface : public FrcSurface {
 public:
  TracedSurface(std::unique_ptr<FrcSurface> inner, std::shared_ptr<const FrcTrace> trace)
      : inner_(std::move(inner)), trace_(std::move(trace)) {}
  ID3D12Resource* texture() const override { return inner_->texture(); }
  unsigned long references() const override {
    FrcTraceEvent e;
    e.call = FrcTraceEvent::Call::references;
    e.texture = inner_->texture();
    e.references = inner_->references();
    (*trace_)(e);
    return e.references;
  }

 private:
  std::unique_ptr<FrcSurface> inner_;
  std::shared_ptr<const FrcTrace> trace_;
};

class TracedComponent : public FrcComponent {
 public:
  TracedComponent(std::unique_ptr<FrcComponent> inner, FrcTrace trace)
      : inner_(std::move(inner)), trace_(std::make_shared<const FrcTrace>(std::move(trace))) {}

  tw_status create() override { return inner_->create(); }
  FrcStatus submit(ID3D12Resource* texture, std::unique_ptr<FrcSurface>& surface) override {
    input_ = texture;
    FrcTraceEvent e;
    e.call = FrcTraceEvent::Call::submit;
    e.before = read(input_);
    e.status = timed(e.ns, [&] { return inner_->submit(texture, surface); });
    e.after = read(input_);
    wrap(surface);
    (*trace_)(e);
    return e.status;
  }
  FrcStatus query(std::unique_ptr<FrcSurface>& output) override {
    FrcTraceEvent e;
    e.call = FrcTraceEvent::Call::query;
    e.before = read(input_);
    e.status = timed(e.ns, [&] { return inner_->query(output); });
    e.after = read(input_);
    // Otherwise it may not be a texture of D3D12.
    if (e.status == FrcStatus::ok && output != nullptr) {
      ID3D12Resource* texture = output->texture();
      e.output = read(texture);
      if (texture != nullptr) e.output_flags = texture->GetDesc().Flags;
    }
    wrap(output);
    (*trace_)(e);
    return e.status;
  }
  FrcStatus reinit() override { return inner_->reinit(); }
  void terminate() override { inner_->terminate(); }

 private:
  void wrap(std::unique_ptr<FrcSurface>& surface) {
    if (surface != nullptr) surface = std::make_unique<TracedSurface>(std::move(surface), trace_);
  }

  std::unique_ptr<FrcComponent> inner_;
  std::shared_ptr<const FrcTrace> trace_;
  ID3D12Resource* input_ = nullptr;  // one of the engine, which keeps them all until its end
};

}  // namespace

std::unique_ptr<FrcComponent> trace_frc(std::unique_ptr<FrcComponent> component, FrcTrace trace) {
  if (trace == nullptr) return component;
  return std::make_unique<TracedComponent>(std::move(component), std::move(trace));
}

}  // namespace tw
