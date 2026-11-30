#include "bench_stats.h"

#include <algorithm>
#include <stdexcept>

namespace tw::bench {

int64_t percentile(const std::vector<int64_t>& sorted, unsigned percent) {
  if (sorted.empty() || percent < 1 || percent > 100) throw std::invalid_argument("percentile");
  return sorted[(sorted.size() * percent + 99) / 100 - 1];
}

Summary summarize(std::vector<int64_t> samples) {
  std::erase(samples, kNone);
  Summary out;
  if (samples.empty()) return out;
  std::sort(samples.begin(), samples.end());
  double sum = 0;
  for (const int64_t s : samples) sum += static_cast<double>(s);
  out.count = samples.size();
  out.mean = sum / static_cast<double>(samples.size());
  out.p50 = percentile(samples, 50);
  out.p95 = percentile(samples, 95);
  out.p99 = percentile(samples, 99);
  out.max = samples.back();
  return out;
}

}  // namespace tw::bench
