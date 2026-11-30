#ifndef TWEENLANE_TOOLS_TW_BENCH_BENCH_STATS_H
#define TWEENLANE_TOOLS_TW_BENCH_BENCH_STATS_H

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace tw::bench {

// A measure that does not exist. Not 0 or -1: a converted time may be any small number.
inline constexpr int64_t kNone = std::numeric_limits<int64_t>::min();

// Nearest rank: the smallest sample such that at least `percent` % of the samples are not above it,
// that is, number ceil(percent * n / 100) of the sorted samples, counting from 1. No interpolation.
// `sorted` is in ascending order and not empty; percent is from 1 to 100.
int64_t percentile(const std::vector<int64_t>& sorted, unsigned percent);

struct Summary {
  size_t count = 0;  // 0: the other fields mean nothing
  double mean = 0;
  int64_t p50 = 0, p95 = 0, p99 = 0, max = 0;
};

// In any order. The samples that are kNone are left out.
Summary summarize(std::vector<int64_t> samples);

}  // namespace tw::bench

#endif  // TWEENLANE_TOOLS_TW_BENCH_BENCH_STATS_H
