#ifndef TWEENLANE_ENGINES_FRC_H
#define TWEENLANE_ENGINES_FRC_H

// What the engine needs from a frame rate conversion component, and nothing of AMF in it: the tests
// put a fake one here, which checks how it is used. The real one is in amf.cpp.

#include <d3d12.h>

#include <memory>

#include "core/engine.h"
#include "tweenlane/tweenlane.h"

namespace tw {

// A reference to a surface of the component. Destroying it lets the component reuse the texture of
// an output, or forget that of an input, at once: not before the GPU has passed its last use.
class FrcSurface {
 public:
  virtual ~FrcSurface() = default;
  virtual ID3D12Resource* texture() const = 0;
  // To the surface, this one included.
  virtual unsigned long references() const = 0;
  // Somebody else, the component that is, has a reference as well.
  bool held_elsewhere() const { return references() > 1; }
};

enum class FrcStatus {
  ok,
  none,    // taken, and there is nothing to give
  full,    // submit: not taken
  eof,     // it gives nothing any more until reinit()
  failed,  // nothing can be said about what the GPU will still do
};

class FrcComponent {
 public:
  virtual ~FrcComponent() = default;
  virtual tw_status create() = 0;
  // The texture carries its state and its fence as private data (core/D3D12AMF.h). `surface` is set
  // whenever the component has seen the texture, also when it did not take it.
  virtual FrcStatus submit(ID3D12Resource* texture, std::unique_ptr<FrcSurface>& surface) = 0;
  virtual FrcStatus query(std::unique_ptr<FrcSurface>& output) = 0;
  // Drops the history. This and terminate(): only when the GPU has nothing of the component to do.
  virtual FrcStatus reinit() = 0;
  virtual void terminate() = 0;
};

// Creates the component, and an engine on it.
tw_status make_frc_engine(const tw_setup& setup, std::unique_ptr<FrcComponent> component,
                          std::unique_ptr<Engine>& out);

}  // namespace tw

#endif  // TWEENLANE_ENGINES_FRC_H