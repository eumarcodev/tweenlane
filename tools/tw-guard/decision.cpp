#include "decision.h"

namespace tw::guard {

const char* reason_name(Reason reason) {
  switch (reason) {
    case Reason::none: return "none";
    case Reason::committed_low: return "committed_low";
    case Reason::ram_low: return "ram_low";
    case Reason::vram_low: return "vram_low";
    case Reason::committed_unreadable: return "committed_unreadable";
    case Reason::ram_unreadable: return "ram_unreadable";
    case Reason::vram_unreadable: return "vram_unreadable";
    case Reason::hang: return "hang";
    case Reason::job_limit: return "job_limit";
  }
  return "unknown";
}

Reason gate(const Limits& limits, const Reading& r) {
  if (!r.committed) return Reason::committed_unreadable;
  if (!r.ram) return Reason::ram_unreadable;
  if (limits.watch_vram && !r.vram) return Reason::vram_unreadable;
  if (*r.committed < limits.committed_start) return Reason::committed_low;
  if (*r.ram < limits.ram_start) return Reason::ram_low;
  if (limits.watch_vram && *r.vram < limits.vram_start) return Reason::vram_low;
  return Reason::none;
}

Watch::Watch(const Limits& limits, uint64_t now, const Reading& first)
    : limits_(limits), committed_time_(now), ram_time_(now), vram_time_(now), beat_time_(now) {
  sample(now, first);
}

void Watch::sample(uint64_t time, const Reading& r) {
  const auto keep = [time](const std::optional<uint64_t>& value, std::optional<uint64_t>& minimum,
                           uint64_t& last_good) {
    if (!value) return;
    last_good = time;
    if (!minimum || *value < *minimum) minimum = value;
  };
  keep(r.committed, minimum_.committed, committed_time_);
  keep(r.ram, minimum_.ram, ram_time_);
  if (limits_.watch_vram) keep(r.vram, minimum_.vram, vram_time_);
}

void Watch::beat(uint64_t time) { beat_time_ = time; }

Reason Watch::check(uint64_t now) const {
  // The other thread may have recorded a time after `now` was read: that is age zero.
  const auto older = [now](uint64_t time, uint64_t age) { return now > time && now - time > age; };

  if (minimum_.committed && *minimum_.committed < limits_.committed_abort) {
    return Reason::committed_low;
  }
  if (minimum_.ram && *minimum_.ram < limits_.ram_abort) return Reason::ram_low;
  if (limits_.watch_vram && minimum_.vram && *minimum_.vram < limits_.vram_abort) {
    return Reason::vram_low;
  }
  if (older(committed_time_, limits_.unreadable_ms)) return Reason::committed_unreadable;
  if (older(ram_time_, limits_.unreadable_ms)) return Reason::ram_unreadable;
  if (limits_.watch_vram && older(vram_time_, limits_.unreadable_ms)) {
    return Reason::vram_unreadable;
  }
  if (limits_.watch_heartbeat && older(beat_time_, limits_.hang_ms)) return Reason::hang;
  return Reason::none;
}

}  // namespace tw::guard
