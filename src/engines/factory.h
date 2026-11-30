#ifndef TWEENLANE_ENGINES_FACTORY_H
#define TWEENLANE_ENGINES_FACTORY_H

#include <memory>

#include "core/engine.h"
#include "tweenlane/tweenlane.h"

namespace tw {

// The engine that setup.engine names, for a setup that was already checked. TW_UNSUPPORTED for the
// engines that do not exist yet; the other errors say why the engine could not be built.
tw_status make_engine(const tw_setup& setup, std::unique_ptr<Engine>& out);

}  // namespace tw

#endif  // TWEENLANE_ENGINES_FACTORY_H
