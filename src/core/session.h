#ifndef TWEENLANE_CORE_SESSION_H
#define TWEENLANE_CORE_SESSION_H

#include <memory>

#include "engine.h"
#include "tweenlane/tweenlane.h"

namespace tw {

// tw_open with an engine given by the caller. setup->engine only has to be a valid value.
tw_status open_session(const tw_setup* setup, std::unique_ptr<Engine> engine, tw_session** out);

// For the benchmark. GPU timestamps of one pair, in ticks of the queue of the session.
struct PairTicks {
  uint64_t copy_begin = 0;  // the copy of picture B into the session
  uint64_t copy_end = 0;
  uint64_t begin = 0;  // the engine; the same as `end` with an external one
  uint64_t end = 0;
};

// Those of the last result that tw_take gave. False if it has none (see tw_tween.gpu_ns).
bool last_ticks(const tw_session* session, PairTicks& out);

// The queue the session works on. Borrowed: for GetClockCalibration and GetTimestampFrequency only.
ID3D12CommandQueue* session_queue(const tw_session* session);

// Video memory the engine allocated by itself; tw_stats.vram_bytes does not include it.
uint64_t engine_bytes(const tw_session* session);

// Ticks to nanoseconds, rounded down. 0 if the frequency is 0 or the order is wrong.
uint64_t ticks_to_ns(uint64_t begin, uint64_t end, uint64_t frequency);

}  // namespace tw

#endif  // TWEENLANE_CORE_SESSION_H
