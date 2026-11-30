#ifndef TWEENLANE_ENGINES_AMF_H
#define TWEENLANE_ENGINES_AMF_H

#include <cstdint>
#include <memory>
#include <string>

#include "core/engine.h"
#include "frc_trace.h"
#include "tweenlane/tweenlane.h"

namespace tw {

struct AmfOptions {
  bool high = false;     // FRC_PROFILE_HIGH; otherwise SUPER
  bool fallback = true;  // low confidence: blend A and B; otherwise repeat one of them
  FrcTrace trace;        // for tests: told of every call into FRC. Null: nothing is added to them
};

// AMD's frame rate conversion (FRC), by the AMF runtime that the driver installed. Only the pair
// (A, B) is used, never a later picture. TW_UNSUPPORTED: the adapter is not AMD's, the runtime is
// missing, older than the headers in third_party/amf, or refuses the size.
tw_status make_amf_engine(const tw_setup& setup, const AmfOptions& options,
                          std::unique_ptr<Engine>& out);

// Version of the runtime that was loaded last, "1.5.3.0". Empty if none was.
std::string amf_version();

// For tests: loads a runtime by its full path, or by name from the system folder only. Once its AMFInit
// was called it stays loaded, like the runtime of the sessions.
tw_status probe_amf_runtime(const wchar_t* dll);

}  // namespace tw

#endif  // TWEENLANE_ENGINES_AMF_H
