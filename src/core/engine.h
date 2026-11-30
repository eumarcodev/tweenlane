#ifndef TWEENLANE_CORE_ENGINE_H
#define TWEENLANE_CORE_ENGINE_H

#include <d3d12.h>

#include <cstdint>

namespace tw {

class ExternalEngine;

// What generates the tween. One engine belongs to one session.
class Engine {
 public:
  virtual ~Engine() = default;

  // Records the work of one pair on an open compute command list. The three textures come in the
  // COMMON state and must be left in it. Returns false to say "hold": the list is then thrown
  // away without being executed. Must not wait for the GPU.
  virtual bool record(ID3D12GraphicsCommandList* list, ID3D12Resource* a, ID3D12Resource* b,
                      ID3D12Resource* out) = 0;

  // Not null for an engine that submits its own GPU work: record() is then never called.
  virtual ExternalEngine* external() { return nullptr; }

  // Video memory the engine allocated by itself, in bytes.
  virtual uint64_t vram_bytes() const { return 0; }
};

struct ExternalPair {
  ID3D12Resource* a = nullptr;
  ID3D12Resource* b = nullptr;
  // A is the B of the last pair process() was called with, whatever it answered.
  bool contiguous = false;
  // After this value both textures are in COMMON and hold their pictures. The GPU must wait on it.
  ID3D12Fence* fence = nullptr;
  uint64_t value = 0;
  // The session is done with the last pair, the copy of its result included, after this value.
  uint64_t previous = 0;
};

struct ExternalResult {
  // The tween, of the size and format of the pair. Null: hold. It must not change, nor be reused,
  // until the next call of process(), which is made only after the GPU has ended this pair.
  ID3D12Resource* texture = nullptr;
  D3D12_RESOURCE_STATES texture_state = D3D12_RESOURCE_STATE_COMMON;  // put back after the copy
  // GPU work was submitted. The session waits for `waits` on its queue, for a hold as well, before
  // it reads the texture, brings A and B back to COMMON and reuses them.
  bool submitted = false;
  D3D12_RESOURCE_STATES a_state = D3D12_RESOURCE_STATE_COMMON;
  D3D12_RESOURCE_STATES b_state = D3D12_RESOURCE_STATE_COMMON;
  struct Wait {
    ID3D12Fence* fence = nullptr;  // null: none
    uint64_t value = 0;
  };
  Wait waits[5];
};

// An engine with a queue of its own (a vendor's runtime). Its GPU time cannot be measured from here.
class ExternalEngine : public Engine {
 public:
  bool record(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*,
              ID3D12Resource*) final {
    return false;
  }
  ExternalEngine* external() final { return this; }

  // Submits the work of one pair. Must not wait for the GPU. False: failure, which ends the
  // session; what was submitted can then not be tracked, so tw_close leaks everything.
  virtual bool process(const ExternalPair& pair, ExternalResult& result) = 0;
};

}  // namespace tw

#endif  // TWEENLANE_CORE_ENGINE_H
