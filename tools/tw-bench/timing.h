#ifndef TWEENLANE_TOOLS_TW_BENCH_TIMING_H
#define TWEENLANE_TOOLS_TW_BENCH_TIMING_H

#include <cstdint>
#include <string>
#include <vector>

#include "bench_gpu.h"
#include "bench_stats.h"

namespace tw::bench {

struct TimingOptions : RunOptions {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = TW_FORMAT_RGBA8;
  uint32_t rate = 30;  // pairs per second; 0 is "max": each pair starts when the last one is ready
  double seconds = 0;
  double warmup = 0;
  // Presentation delay of the session. Negative: half an interval plus the generation ceiling of
  // section 2 of the plan (10 ms up to 30 pairs/s, 8.3 ms above), so that a tween is late when it
  // is not taken by the feed deadline of B plus the ceiling plus the margin of the session (2 ms).
  int64_t delay_ns = -1;
  EngineFactory engine_factory;  // tests: used instead of `engine`
};

// What was measured for picture k, that is, for the pair (k-1, k). Times in ns.
struct TimingSample {
  int64_t feed_lateness = kNone;  // start of tw_feed after its deadline; none in max mode
  int64_t feed_cpu = kNone;
  int64_t take_cpu = kNone;
  int64_t gpu = kNone;                 // the engine, between timestamps; none if external
  int64_t copy = kNone;                // the copy of the picture, between timestamps
  int64_t feed_to_copy_begin = kNone;  // timestamps converted with GetClockCalibration
  int64_t feed_to_gpu_end = kNone;     // same
  int64_t feed_to_ready = kNone;       // from before tw_feed until the waiting thread ran
  bool fed = false;                 // false: TW_FULL
  bool ok = false;                  // TW_OK; otherwise TW_HOLD, see `reason`
  uint32_t reason = TW_REASON_NONE;
};

struct TimingResult {
  std::vector<TimingSample> samples;  // by picture; picture 0 has no pair
  size_t first_measured = 0;          // the pictures before it are warm-up
  uint64_t expected_pairs = 0;        // rate * seconds; in max mode, the pairs that were fed
};

// What became of each expected pair. Every pair is in exactly one class.
struct TimingCounts {
  uint64_t delivered = 0;
  uint64_t late = 0;
  uint64_t busy = 0;
  uint64_t full = 0;
  uint64_t engine_hold = 0;
  uint64_t no_result = 0;    // fed, but there was nothing to generate (the gap after a full one)
  uint64_t missed_feed = 0;  // never fed. A feed that is late is fed anyway, and counted apart
};
TimingCounts count_pairs(const TimingResult& result);

// Empty if the run can be used; otherwise the reason why not.
std::string invalid_reason(const TimingResult& result);

// One of the fields above, for the measured pairs only.
Summary summarize(const TimingResult& result, int64_t TimingSample::* field);

// Runs and returns the JSON text. Throws ExitError.
std::string run_timing(const TimingOptions& options, TimingResult& result);

}  // namespace tw::bench

#endif  // TWEENLANE_TOOLS_TW_BENCH_TIMING_H
