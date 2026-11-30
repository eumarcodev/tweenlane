#ifndef TWEENLANE_ENGINES_HOLD_H
#define TWEENLANE_ENGINES_HOLD_H

#include <memory>

#include "core/engine.h"

namespace tw {

// The tween is a copy of picture A.
std::unique_ptr<Engine> make_hold_engine();

}  // namespace tw

#endif  // TWEENLANE_ENGINES_HOLD_H
