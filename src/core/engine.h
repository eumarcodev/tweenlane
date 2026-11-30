#ifndef TWEENLANE_CORE_ENGINE_H
#define TWEENLANE_CORE_ENGINE_H

#include <d3d12.h>

#include <cstdint>

namespace tw {

// What generates the tween. One engine belongs to one session.
class Engine {
 public:
  virtual ~Engine() = default;

  // Records the work of one pair on an open compute command list. The three textures come in the
  // COMMON state and must be left in it. Returns false to say "hold": the list is then thrown
  // away without being executed. Must not wait for the GPU.
  virtual bool record(ID3D12GraphicsCommandList* list, ID3D12Resource* a, ID3D12Resource* b,
                      ID3D12Resource* out) = 0;

  // Video memory the engine allocated by itself, in bytes.
  virtual uint64_t vram_bytes() const { return 0; }
};

}  // namespace tw

#endif  // TWEENLANE_CORE_ENGINE_H
