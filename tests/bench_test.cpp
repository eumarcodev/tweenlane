// The parts of the benchmark that need no GPU.

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "bench_json.h"
#include "bench_pacer.h"
#include "bench_stats.h"
#include "check.h"
#include "timing.h"
#include "vram.h"

namespace {

using namespace tw::bench;

void test_percentile() {
  std::vector<int64_t> v(100);
  std::iota(v.begin(), v.end(), 1);  // 1 to 100: percentile p is p
  for (unsigned p : {1u, 50u, 95u, 99u, 100u}) TW_CHECK(percentile(v, p) == static_cast<int64_t>(p));
  TW_CHECK(percentile({7}, 1) == 7 && percentile({7}, 100) == 7);
  TW_CHECK(percentile({10, 20}, 50) == 10 && percentile({10, 20}, 51) == 20);
  TW_CHECK(percentile({10, 20, 30}, 50) == 20 && percentile({10, 20, 30}, 99) == 30);
  TW_CHECK(percentile({10, 20, 30}, 33) == 10 && percentile({10, 20, 30}, 34) == 20);
  v.resize(101);
  std::iota(v.begin(), v.end(), 1);
  TW_CHECK(percentile(v, 50) == 51 && percentile(v, 95) == 96 && percentile(v, 99) == 100);
  v.resize(99);
  TW_CHECK(percentile(v, 99) == 99 && percentile(v, 95) == 95 && percentile(v, 50) == 50);
  for (unsigned bad : {0u, 101u}) {
    bool thrown = false;
    try {
      percentile(v, bad);
    } catch (const std::invalid_argument&) {
      thrown = true;
    }
    TW_CHECK(thrown);
  }

  const Summary s = summarize({30, kNone, 10, 20, kNone, 100});
  TW_CHECK(s.count == 4 && s.mean == 40 && s.p50 == 20 && s.p95 == 100 && s.p99 == 100);
  TW_CHECK(s.max == 100);
  TW_CHECK(summarize(std::vector<int64_t>{kNone}).count == 0);
  // A converted time may be a little negative: it counts.
  TW_CHECK(summarize({-1, 1}).count == 2 && summarize({-1, 1}).mean == 0);

  TimingResult r;
  for (int64_t i = 0; i < 4; ++i) {
    r.samples.emplace_back();
    r.samples.back().gpu = i == 2 ? kNone : 100 * i;
    r.samples.back().feed_cpu = 1;
  }
  r.first_measured = 1;  // the warm-up is left out
  TW_CHECK(summarize(r, &TimingSample::gpu).count == 2);
  TW_CHECK(summarize(r, &TimingSample::gpu).mean == 200);
}

void test_counts() {
  TimingResult r;
  const auto add = [&](bool fed, bool ok, tw_reason reason, int64_t ready) {
    TimingSample s;
    s.fed = fed;
    s.ok = ok;
    s.reason = reason;
    s.feed_to_ready = ready;
    r.samples.push_back(s);
  };
  add(true, false, TW_REASON_FIRST, kNone);
  add(true, true, TW_REASON_NONE, 5);  // warm-up
  r.first_measured = 2;
  add(true, true, TW_REASON_NONE, 10);
  add(true, false, TW_REASON_LATE, 90);  // the slow one is in the numbers
  add(true, false, TW_REASON_BUSY, kNone);
  add(false, false, TW_REASON_NONE, kNone);
  add(true, false, TW_REASON_GAP, kNone);
  add(true, false, TW_REASON_ENGINE, kNone);
  r.expected_pairs = 6;
  TimingCounts c = count_pairs(r);
  TW_CHECK(c.delivered == 1 && c.late == 1 && c.busy == 1 && c.full == 1);
  TW_CHECK(c.no_result == 1 && c.engine_hold == 1 && c.missed_feed == 0);
  TW_CHECK(invalid_reason(r).empty());
  TW_CHECK(summarize(r, &TimingSample::feed_to_ready).count == 2);
  TW_CHECK(summarize(r, &TimingSample::feed_to_ready).max == 90);
  r.expected_pairs = 8;
  TW_CHECK(count_pairs(r).missed_feed == 2 && !invalid_reason(r).empty());
  r.expected_pairs = 5;
  TW_CHECK(!invalid_reason(r).empty());
  r.expected_pairs = 6;
  r.samples[3].feed_to_ready = kNone;  // a late pair without its time: never silently left out
  TW_CHECK(!invalid_reason(r).empty());
  r.samples[3].feed_to_ready = 90;
  r.samples[1].feed_to_ready = kNone;
  TW_CHECK(!invalid_reason(r).empty());  // no warm-up
}

// Sleeps with an error, like a real timer: sometimes late, sometimes early, sometimes an event.
struct FakeClock {
  int64_t time = 0;
  int64_t late = 0;  // of the next wait
  int events = 0;    // to give before the time comes
  int waits = 0;
  int64_t now() const { return time; }
  bool wait(int64_t until) {
    ++waits;
    if (events > 0) {
      --events;
      time += (until - time) / 2;
      return true;
    }
    time = until + late;
    return false;
  }
};

void test_pacer() {
  TW_CHECK(deadline_ns(5, 0, 30) == 5 && deadline_ns(5, 1, 30) == 5 + 33'333'333);
  TW_CHECK(deadline_ns(0, 30, 30) == 1'000'000'000);
  TW_CHECK(deadline_ns(0, 3, 30) == 100'000'000);
  TW_CHECK(deadline_ns(0, 60ull * 3600 * 24, 60) == 86'400'000'000'000);

  // A day of random lateness does not move the deadlines, and nothing is skipped.
  std::mt19937 random(1);
  FakeClock clock;
  const int64_t origin = 1000;
  int64_t worst = 0;
  for (uint64_t k = 0; k < 100'000; ++k) {
    clock.late = random() % 900'000;
    const int64_t lateness = wait_until(clock, deadline_ns(origin, k, 60), [] {});
    worst = std::max(worst, lateness);
    TW_CHECK(clock.time == deadline_ns(origin, k, 60) + lateness && lateness >= 0);
  }
  TW_CHECK(worst < 900'000);
  TW_CHECK(clock.time - deadline_ns(origin, 99'999, 60) < 900'000);

  // After a stall of 3.5 intervals the missed ones come at once, and the next is on its time.
  FakeClock stalled;
  stalled.time = deadline_ns(0, 13, 30) + 16'000'000;
  for (uint64_t k = 10; k <= 13; ++k) {
    const int64_t lateness = wait_until(stalled, deadline_ns(0, k, 30), [] {});
    TW_CHECK(stalled.waits == 0 && lateness == stalled.time - deadline_ns(0, k, 30));
    TW_CHECK(lateness > kMissedNs);
  }
  TW_CHECK(wait_until(stalled, deadline_ns(0, 14, 30), [] {}) == 0 && stalled.waits == 1);

  // Waking up early is not arriving, and every event is told.
  FakeClock early;
  early.late = -100;
  early.time = 0;
  early.events = 3;
  int events = 0;
  struct Once {
    FakeClock& c;
    int64_t now() const { return c.now(); }
    bool wait(int64_t until) {
      const bool event = c.wait(until);
      if (!event) c.late = 0;
      return event;
    }
  } once{early};
  TW_CHECK(wait_until(once, 1'000'000, [&] { ++events; }) == 0);
  TW_CHECK(events == 3 && early.time == 1'000'000 && early.waits == 5);
}

void test_budget() {
  TW_CHECK(!over_budget(900, 1000) && over_budget(901, 1000));
  TW_CHECK(!over_budget(8, 9) && over_budget(9, 9));  // 8.1
  TW_CHECK(over_budget(1, 0) && !over_budget(0, 0));
  TW_CHECK(over_budget(UINT64_MAX, UINT64_MAX) && !over_budget(UINT64_MAX / 10 * 9, UINT64_MAX));
}

void test_engine_instance() {
  const LUID luid = {0xF4A2, 0};
  const EngineId id = parse_engine_instance(
      L"pid_4_luid_0x00000000_0x0000f4a2_phys_0_eng_13_engtype_VideoDecode", luid);
  TW_CHECK(id.type == L"VideoDecode" && id.number == L"13");
  TW_CHECK(parse_engine_instance(L"pid_4_luid_0x00000000_0x0000F4A2_phys_0_eng_0_engtype_3D", luid)
               .type == L"3D");
  TW_CHECK(parse_engine_instance(L"pid_4_luid_0x00000000_0x0000F4A2_phys_0_eng_7_engtype_", luid)
               .type == L"unnamed");
  // Another adapter, and things that are not an engine.
  for (const wchar_t* bad : {L"pid_4_luid_0x00000001_0x0000F4A2_phys_0_eng_0_engtype_3D",
                             L"pid_4_luid_0x00000000_0x0000F4A3_phys_0_eng_0_engtype_3D",
                             L"pid_4_luid_0x00000000_0x0000F4A2_phys_0", L"_Total", L""}) {
    TW_CHECK(parse_engine_instance(bad, luid).type.empty());
  }
}

void test_json() {
  Json j;
  j.open().field("a", 1).field("b", "x\"\\\n").key("c").open('[').value(true).null().close(']');
  j.key("d").open().close().field("e", 0.5).field("f", std::nan("")).field("g", -7ll);
  j.field("h", std::string("ok")).key("i").open('[').open().close().open().close().close(']');
  j.close();
  const std::string want =
      R"({"a":1,"b":"x\"\\\u000a","c":[true,null],"d":{},"e":0.5,"f":null,"g":-7,)"
      R"("h":"ok","i":[{},{}]})";
  TW_CHECK(j.text() == want);
  TW_CHECK(file_name(L"C:\\Users\\someone\\clip.mkv") == "clip.mkv");
  TW_CHECK(file_name(L"a/b.mkv") == "b.mkv" && file_name(L"c.mkv") == "c.mkv");
  TW_CHECK(file_name(L"C:clip.mkv") == "clip.mkv");
}

}  // namespace

int main() {
  test_percentile();
  test_counts();
  test_pacer();
  test_budget();
  test_engine_instance();
  test_json();
  return TW_CHECK_RESULT();
}
