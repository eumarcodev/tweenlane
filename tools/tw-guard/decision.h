#ifndef TWEENLANE_TOOLS_TW_GUARD_DECISION_H
#define TWEENLANE_TOOLS_TW_GUARD_DECISION_H

// When to refuse a start and when to abort. No Windows calls, so it can be unit tested.

#include <cstdint>
#include <optional>

namespace tw::guard {

inline constexpr uint64_t kMB = 1024ull * 1024ull;

// Free memory in bytes. No value means the sensor could not be read.
struct Reading {
  std::optional<uint64_t> committed;  // system commit limit minus commit total
  std::optional<uint64_t> ram;        // available physical memory
  std::optional<uint64_t> vram;       // free dedicated memory of the main adapter
};

// Defaults: section 6.5 of docs/PLAN.md. Being exactly at a limit is allowed.
struct Limits {
  uint64_t committed_start = 12 * 1024 * kMB;
  uint64_t committed_abort = 6 * 1024 * kMB;
  uint64_t ram_start = 8 * 1024 * kMB;
  uint64_t ram_abort = 3 * 1024 * kMB;
  uint64_t vram_start = 4 * 1024 * kMB;
  uint64_t vram_abort = 1536 * kMB;
  uint64_t job = 6 * 1024 * kMB;
  uint64_t hang_ms = 5000;
  uint64_t unreadable_ms = 500;
  bool watch_vram = true;
  bool watch_heartbeat = false;
};

enum class Reason {
  none,
  committed_low,
  ram_low,
  vram_low,
  committed_unreadable,
  ram_unreadable,
  vram_unreadable,
  hang,
  job_limit,
};

const char* reason_name(Reason reason);

// The start gate. Reason::none means the test may start.
Reason gate(const Limits& limits, const Reading& reading);

// Follows one run. Times are milliseconds of one monotonic clock.
class Watch {
 public:
  // `first` is the reading that passed the gate.
  Watch(const Limits& limits, uint64_t now, const Reading& first);

  // A low reading is remembered, so a later good one cannot hide it.
  void sample(uint64_t time, const Reading& reading);
  void beat(uint64_t time);

  // Reason::none means keep running. Also catches a sensor that stopped answering.
  Reason check(uint64_t now) const;

  const Reading& minimum() const { return minimum_; }

 private:
  Limits limits_;
  uint64_t committed_time_, ram_time_, vram_time_, beat_time_;
  Reading minimum_;
};

}  // namespace tw::guard

#endif  // TWEENLANE_TOOLS_TW_GUARD_DECISION_H
