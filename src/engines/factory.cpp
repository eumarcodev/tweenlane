#include "factory.h"

#include "blend.h"
#include "hold.h"

namespace tw {

tw_status make_engine(const tw_setup& setup, std::unique_ptr<Engine>& out, const AmfOptions& amf) {
  out.reset();
  switch (setup.engine) {
    case TW_ENGINE_HOLD:
      out = make_hold_engine();
      return TW_OK;
    case TW_ENGINE_BLEND:
      return make_blend_engine(setup, out);
    case TW_ENGINE_AMF:
      return make_amf_engine(setup, amf, out);
    default:
      return TW_UNSUPPORTED;
  }
}

}  // namespace tw
