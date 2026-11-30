#ifndef TWEENLANE_CORE_SESSION_H
#define TWEENLANE_CORE_SESSION_H

#include <memory>

#include "engine.h"
#include "tweenlane/tweenlane.h"

namespace tw {

// tw_open with an engine given by the caller. setup->engine only has to be a valid value.
tw_status open_session(const tw_setup* setup, std::unique_ptr<Engine> engine, tw_session** out);

}  // namespace tw

#endif  // TWEENLANE_CORE_SESSION_H
