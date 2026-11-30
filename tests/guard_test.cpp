#include "check.h"
#include "decision.h"

using namespace tw::guard;

namespace {

constexpr uint64_t kGB = 1024 * kMB;

Limits hang_limits() {
  Limits limits;
  limits.watch_heartbeat = true;
  return limits;
}

Reading plenty() { return {64 * kGB, 32 * kGB, 16 * kGB}; }

void test_defaults() {
  const Limits l;
  TW_CHECK(l.committed_start == 12 * kGB && l.committed_abort == 6 * kGB);
  TW_CHECK(l.ram_start == 8 * kGB && l.ram_abort == 3 * kGB);
  TW_CHECK(l.vram_start == 4 * kGB && l.vram_abort == 3 * kGB / 2);
  TW_CHECK(l.job == 6 * kGB && l.hang_ms == 5000 && l.unreadable_ms == 500);
  TW_CHECK(l.watch_vram && !l.watch_heartbeat);
}

void test_gate() {
  Limits l;
  const Reading at{l.committed_start, l.ram_start, l.vram_start};
  TW_CHECK(gate(l, at) == Reason::none);

  Reading r = at;
  r.committed = l.committed_start - 1;
  TW_CHECK(gate(l, r) == Reason::committed_low);
  r = at;
  r.ram = l.ram_start - 1;
  TW_CHECK(gate(l, r) == Reason::ram_low);
  r = at;
  r.vram = l.vram_start - 1;
  TW_CHECK(gate(l, r) == Reason::vram_low);

  r = at;
  r.committed.reset();
  TW_CHECK(gate(l, r) == Reason::committed_unreadable);
  r = at;
  r.ram.reset();
  TW_CHECK(gate(l, r) == Reason::ram_unreadable);
  r = at;
  r.vram.reset();
  TW_CHECK(gate(l, r) == Reason::vram_unreadable);

  // Without VRAM only the VRAM sensor is ignored.
  l.watch_vram = false;
  TW_CHECK(gate(l, r) == Reason::none);
  r.vram = 0;
  TW_CHECK(gate(l, r) == Reason::none);
  r.ram.reset();
  TW_CHECK(gate(l, r) == Reason::ram_unreadable);
}

Reason after(const Limits& limits, const Reading& reading) {
  Watch watch(limits, 1000, plenty());
  watch.sample(1100, reading);
  return watch.check(1100);
}

void test_abort_limits() {
  Limits l;
  const Reading at{l.committed_abort, l.ram_abort, l.vram_abort};
  TW_CHECK(after(l, at) == Reason::none);

  Reading r = at;
  r.committed = l.committed_abort - 1;
  TW_CHECK(after(l, r) == Reason::committed_low);
  r = at;
  r.ram = l.ram_abort - 1;
  TW_CHECK(after(l, r) == Reason::ram_low);
  r = at;
  r.vram = l.vram_abort - 1;
  TW_CHECK(after(l, r) == Reason::vram_low);
  l.watch_vram = false;
  TW_CHECK(after(l, r) == Reason::none);

  // The first reading counts too.
  r = plenty();
  r.ram = 0;
  TW_CHECK(Watch(l, 1000, r).check(1000) == Reason::ram_low);

  // A later good reading does not hide a low one, and the minimums are kept per sensor.
  Watch watch(Limits{}, 1000, plenty());
  watch.sample(1100, {7 * kGB, 5 * kGB, 1 * kGB});
  watch.sample(1200, {8 * kGB, 4 * kGB, 16 * kGB});
  TW_CHECK(watch.check(1200) == Reason::vram_low);
  TW_CHECK(watch.minimum().committed == 7 * kGB);
  TW_CHECK(watch.minimum().ram == 4 * kGB);
  TW_CHECK(watch.minimum().vram == 1 * kGB);
}

// Good readings every 100 ms, except one sensor.
Reason with_lost_sensor(std::optional<uint64_t> Reading::* lost, uint64_t now, bool vram = true) {
  Limits limits;
  limits.watch_vram = vram;
  Watch watch(limits, 1000, plenty());
  Reading reading = plenty();
  reading.*lost = std::nullopt;
  for (uint64_t t = 1100; t <= now; t += 100) watch.sample(t, reading);
  return watch.check(now);
}

void test_unreadable() {
  TW_CHECK(with_lost_sensor(&Reading::committed, 1500) == Reason::none);
  TW_CHECK(with_lost_sensor(&Reading::committed, 1501) == Reason::committed_unreadable);
  TW_CHECK(with_lost_sensor(&Reading::ram, 1500) == Reason::none);
  TW_CHECK(with_lost_sensor(&Reading::ram, 1501) == Reason::ram_unreadable);
  TW_CHECK(with_lost_sensor(&Reading::vram, 1500) == Reason::none);
  TW_CHECK(with_lost_sensor(&Reading::vram, 1501) == Reason::vram_unreadable);
  TW_CHECK(with_lost_sensor(&Reading::vram, 1501, false) == Reason::none);

  // A sensor thread that stopped answering gives no samples at all.
  Watch watch(Limits{}, 1000, plenty());
  watch.sample(1100, plenty());
  TW_CHECK(watch.check(1600) == Reason::none);
  TW_CHECK(watch.check(1601) == Reason::committed_unreadable);

  // A good reading in time clears the count.
  watch.sample(1600, plenty());
  TW_CHECK(watch.check(2100) == Reason::none);
  // A sample newer than the clock value of the check is not old.
  TW_CHECK(watch.check(1590) == Reason::none);
}

void test_hang() {
  Watch watch(hang_limits(), 1000, plenty());
  watch.sample(6000, plenty());
  TW_CHECK(watch.check(6000) == Reason::none);
  watch.sample(6001, plenty());
  TW_CHECK(watch.check(6001) == Reason::hang);
  watch.beat(6001);
  watch.sample(11002, plenty());
  TW_CHECK(watch.check(11001) == Reason::none);
  TW_CHECK(watch.check(11002) == Reason::hang);

  // Off by default.
  Watch no_heartbeat(Limits{}, 1000, plenty());
  no_heartbeat.sample(100000, plenty());
  TW_CHECK(no_heartbeat.check(100000) == Reason::none);
}

}  // namespace

int main() {
  test_defaults();
  test_gate();
  test_abort_limits();
  test_unreadable();
  test_hang();
  return TW_CHECK_RESULT();
}
