#include "hold.h"

#include "core/copy.h"

namespace tw {
namespace {

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  return barrier;
}

class HoldEngine : public Engine {
 public:
  bool record(ID3D12GraphicsCommandList* list, ID3D12Resource* a, ID3D12Resource*,
              ID3D12Resource* out) override {
    D3D12_RESOURCE_BARRIER to[] = {
        transition(a, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE),
        transition(out, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)};
    list->ResourceBarrier(2, to);
    record_copy(list, out, a);  // plane by plane, never CopyResource: see copy.h
    D3D12_RESOURCE_BARRIER back[] = {
        transition(a, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON),
        transition(out, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON)};
    list->ResourceBarrier(2, back);
    return true;
  }
};

}  // namespace

std::unique_ptr<Engine> make_hold_engine() { return std::make_unique<HoldEngine>(); }

}  // namespace tw
