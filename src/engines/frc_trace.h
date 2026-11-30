#ifndef TWEENLANE_ENGINES_FRC_TRACE_H
#define TWEENLANE_ENGINES_FRC_TRACE_H

// For tests: what a component does at each call, as seen from outside. Only reads.

#include <d3d12.h>

#include <cstdint>
#include <functional>
#include <memory>

#include "frc.h"

namespace tw {

// The private data of a texture (core/D3D12AMF.h). What is missing is 0.
struct FrcTextureState {
  const void* texture = nullptr;  // these two: only who they are
  const void* fence = nullptr;
  uint64_t value = 0;
  uint64_t completed = 0;  // of the fence
  UINT state = 0;
};

struct FrcTraceEvent {
  enum class Call { submit, query, references } call = Call::submit;
  FrcStatus status = FrcStatus::ok;
  int64_t ns = 0;  // of the call, without the reads around it
  // Of the last input submitted, around the call.
  FrcTextureState before, after;
  FrcTextureState output;  // query only
  D3D12_RESOURCE_FLAGS output_flags = D3D12_RESOURCE_FLAG_NONE;
  // references only: the surface of this texture, and what Release() said (FrcSurface::references).
  const void* texture = nullptr;
  unsigned long references = 0;
};

using FrcTrace = std::function<void(const FrcTraceEvent&)>;

// A component that reports every call to `trace`. Without one: `component` itself, nothing around it.
std::unique_ptr<FrcComponent> trace_frc(std::unique_ptr<FrcComponent> component, FrcTrace trace);

}  // namespace tw

#endif  // TWEENLANE_ENGINES_FRC_TRACE_H
