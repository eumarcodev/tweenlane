#ifndef TWEENLANE_TOOLS_TW_BENCH_BENCH_PACER_H
#define TWEENLANE_TOOLS_TW_BENCH_BENCH_PACER_H

#include <cstdint>

namespace tw::bench {

// A feed that begins later than this after its deadline counts as a missed deadline.
inline constexpr int64_t kMissedNs = 1'000'000;

// Deadline of event k, at `rate` events per second. Always computed from the origin, so neither
// the rounding nor a late event moves the ones after it.
inline int64_t deadline_ns(int64_t origin, uint64_t k, uint64_t rate) {
  return origin + static_cast<int64_t>(k / rate * 1'000'000'000 + k % rate * 1'000'000'000 / rate);
}

// Waits until the deadline, calling on_event() for each event in between. Returns how late it is.
// After a deadline that already passed it returns at once: nothing is skipped, the caller catches
// up. Clock has `int64_t now()` and `bool wait(int64_t until)`, which returns true for an event
// and false when the time came (it may come back early).
template <typename Clock, typename OnEvent>
int64_t wait_until(Clock& clock, int64_t deadline, OnEvent&& on_event) {
  int64_t now = clock.now();
  while (now < deadline) {
    if (clock.wait(deadline)) on_event();
    now = clock.now();
  }
  return now - deadline;
}

}  // namespace tw::bench

#endif  // TWEENLANE_TOOLS_TW_BENCH_BENCH_PACER_H
