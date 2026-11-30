#ifndef TWEENLANE_TOOLS_TW_BENCH_BENCH_QUALITY_H
#define TWEENLANE_TOOLS_TW_BENCH_BENCH_QUALITY_H

#include <cstdint>
#include <set>
#include <string>

#include "bench_gpu.h"

namespace tw::bench {

struct QualityOptions : RunOptions {
  std::wstring clip;
  std::wstring out_dir;
  // Rate of the pictures that are fed, that is, after the odd frames were dropped. 0: half of the
  // rate of the clip.
  uint32_t fps_num = 0;
  uint32_t fps_den = 0;
  std::set<uint64_t> discontinuities;  // pairs whose B the host marks as a discontinuity
};

// Writes out_dir/generated.mkv and, last of all, out_dir/run.json. On a failure neither is left
// there. Throws ExitError.
void run_quality(const QualityOptions& options);

}  // namespace tw::bench

#endif  // TWEENLANE_TOOLS_TW_BENCH_BENCH_QUALITY_H
