#ifndef TWEENLANE_ENGINES_BLEND_H
#define TWEENLANE_ENGINES_BLEND_H

#include <cstddef>
#include <memory>

#include "core/engine.h"
#include "tweenlane/tweenlane.h"

namespace tw {

// output = (A + B + 1) >> 1 on every 8-bit component, in code values: no gamma, no color
// conversion, alpha included. Runs a compute shader that reads the pictures as UINT and writes
// through a typed UAV, so the result is exact.
//
// TW_UNSUPPORTED if the device cannot store through a typed UAV in the formats it needs (RGBA8:
// R8G8B8A8_UINT; NV12: R8_UINT and R8G8_UINT). There is no other path.
tw_status make_blend_engine(const tw_setup& setup, std::unique_ptr<Engine>& out);

// The same with a shader given by the caller (tests use it to see a refused shader).
tw_status make_blend_engine(const tw_setup& setup, const void* shader, size_t shader_size,
                            std::unique_ptr<Engine>& out);

}  // namespace tw

#endif  // TWEENLANE_ENGINES_BLEND_H
