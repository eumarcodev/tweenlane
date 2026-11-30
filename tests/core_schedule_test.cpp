// The rules of the session, without a device.

#include <cstdint>
#include <deque>
#include <limits>
#include <random>
#include <vector>

#include "check.h"
#include "core/schedule.h"

namespace {

using namespace tw;

constexpr int64_t kMin = std::numeric_limits<int64_t>::min();
constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
constexpr uint64_t kDone = UINT64_MAX - 1;  // the GPU has finished everything
constexpr uint32_t kAllFree = 7;

void test_arithmetic() {
  TW_CHECK(gap_ns(kMin, kMax) == UINT64_MAX);
  TW_CHECK(gap_ns(-1, 1) == 2);
  TW_CHECK(middle_ns(kMin, kMax) == -1);
  TW_CHECK(middle_ns(10, 21) == 15);
  TW_CHECK(middle_ns(-3, 0) == -2);  // rounded down
  TW_CHECK(middle_ns(kMax - 2, kMax) == kMax - 1);
  TW_CHECK(middle_ns(kMin, kMin + 2) == kMin + 1);
  TW_CHECK(add_saturated(kMax - 5, 5) == kMax);
  TW_CHECK(add_saturated(kMax - 4, 5) == kMax);
  TW_CHECK(add_saturated(kMax, kMax) == kMax);
  TW_CHECK(add_saturated(kMin, kMax) == -1);

  // Exactly 1.5x is allowed. With an odd interval 1.5x is not an integer.
  TW_CHECK(!gap_too_long(150, 100));
  TW_CHECK(gap_too_long(151, 100));
  TW_CHECK(!gap_too_long(151, 101));
  TW_CHECK(gap_too_long(152, 101));
  TW_CHECK(!gap_too_long(1, 1));
  TW_CHECK(gap_too_long(2, 1));
  const uint64_t limit = static_cast<uint64_t>(kMax) + static_cast<uint64_t>(kMax) / 2;
  TW_CHECK(!gap_too_long(limit, kMax));
  TW_CHECK(gap_too_long(limit + 1, kMax));
  TW_CHECK(gap_too_long(UINT64_MAX, kMax));
}

void test_memory() {
  TW_CHECK(memory_allowed(1'000'000'000, UINT64_MAX, 0));
  TW_CHECK(!memory_allowed(1'000'000'001, UINT64_MAX, 0));
  TW_CHECK(memory_allowed(90, 100, 0));
  TW_CHECK(!memory_allowed(91, 100, 0));
  TW_CHECK(memory_allowed(90, 1100, 1000));
  TW_CHECK(!memory_allowed(91, 1100, 1000));
  TW_CHECK(memory_allowed(89, 99, 0));  // 89.1
  TW_CHECK(!memory_allowed(90, 99, 0));
  TW_CHECK(!memory_allowed(1, 100, 100));
  TW_CHECK(!memory_allowed(1, 100, 200));  // already over the budget
}

// Feeds one picture and starts the pair, if any.
Schedule::Accepted feed(Schedule& s, int64_t time, uint64_t completed = kDone,
                        bool discontinuity = false, bool repeat = false) {
  const Schedule::Accepted a = s.accept(time, static_cast<uint64_t>(time), discontinuity, repeat,
                                        completed, kAllFree);
  if (a.pair) s.start_pair();
  return a;
}

tw_reason take_hold(Schedule& s) {
  Result r;
  TW_CHECK(s.take(0, kDone, r) == TW_HOLD);
  return r.reason;
}

void test_pairs() {
  Schedule s(100, 1000, 20);
  Result r;
  TW_CHECK(s.take(0, 0, r) == TW_EMPTY);
  Schedule::Accepted a = feed(s, 10);
  TW_CHECK(a.status == TW_OK && a.slot >= 0 && !a.pair);
  TW_CHECK(s.take(0, 0, r) == TW_HOLD);  // a hold does not wait for the GPU
  TW_CHECK(r.reason == TW_REASON_FIRST && r.a_id == 0 && r.b_id == 10 && r.target == 0);

  a = feed(s, 110);
  TW_CHECK(a.pair);
  TW_CHECK(s.take(0, kDone, r) == TW_OK);
  TW_CHECK(r.reason == TW_REASON_NONE && r.a_id == 10 && r.b_id == 110 && r.target == 1060);
  TW_CHECK(s.any_taken());
  TW_CHECK(s.give_back(r.token) >= 0);
  TW_CHECK(!s.any_taken());

  // Repeats change nothing, whatever their time is.
  TW_CHECK(feed(s, 120, kDone, false, true).slot < 0);
  TW_CHECK(feed(s, 50, kDone, false, true).status == TW_OK);
  TW_CHECK(s.stats().repeats == 2 && s.stats().waiting == 0);

  // Bad order: same time, earlier time. The history stays.
  TW_CHECK(feed(s, 110).status == TW_BAD_ORDER);
  TW_CHECK(feed(s, 109).status == TW_BAD_ORDER);
  TW_CHECK(feed(s, 109).slot < 0);
  TW_CHECK(s.stats().bad_order == 3 && s.stats().waiting == 0);
  TW_CHECK(feed(s, 210).pair);
  TW_CHECK(s.take(0, kDone, r) == TW_OK && r.a_id == 110 && r.b_id == 210);
  TW_CHECK(s.give_back(r.token) >= 0);

  // The gap, exactly at 1.5x and one over. The history moves on.
  TW_CHECK(feed(s, 360).pair);
  TW_CHECK(s.take(0, kDone, r) == TW_OK && r.target == 285 + 1000);
  TW_CHECK(s.give_back(r.token) >= 0);
  TW_CHECK(!feed(s, 511).pair);
  TW_CHECK(s.take(0, kDone, r) == TW_HOLD);
  TW_CHECK(r.reason == TW_REASON_GAP && r.a_id == 360 && r.b_id == 511);
  TW_CHECK(feed(s, 611).pair);
  TW_CHECK(s.take(0, kDone, r) == TW_OK && r.a_id == 511);
  TW_CHECK(s.give_back(r.token) >= 0);

  // Discontinuity; also when the marked picture itself was refused.
  TW_CHECK(!feed(s, 700, kDone, true).pair);
  TW_CHECK(take_hold(s) == TW_REASON_DISCONTINUITY);
  TW_CHECK(feed(s, 700, kDone, true).status == TW_BAD_ORDER);
  TW_CHECK(!feed(s, 800).pair);
  TW_CHECK(take_hold(s) == TW_REASON_DISCONTINUITY);
  TW_CHECK(feed(s, 900).pair);

  const tw_stats stats = s.stats();
  TW_CHECK(stats.accepted == 9 && stats.pairs == 5 && stats.delivered == 4);
  TW_CHECK(stats.waiting == 1 && stats.full == 0);
  TW_CHECK(stats.holds[TW_REASON_FIRST] == 1 && stats.holds[TW_REASON_DISCONTINUITY] == 2);
  TW_CHECK(stats.holds[TW_REASON_GAP] == 1);

  // A discontinuity on the first picture is still the first picture, and is used up by it.
  Schedule t(100, 1000, 20);
  feed(t, 0, kDone, true);
  TW_CHECK(take_hold(t) == TW_REASON_FIRST);
  TW_CHECK(feed(t, 100).pair);
}

void test_extremes() {
  Schedule s(kMax, kMax, kMax);
  Result r;
  feed(s, kMin);
  TW_CHECK(feed(s, kMin).status == TW_BAD_ORDER);
  take_hold(s);
  TW_CHECK(!feed(s, kMax).pair);  // the longest gap there is
  TW_CHECK(s.take(0, kDone, r) == TW_HOLD);
  TW_CHECK(r.reason == TW_REASON_GAP && r.target == kMax - 1);
  TW_CHECK(feed(s, kMax).status == TW_BAD_ORDER);

  Schedule t(kMax, kMax, kMax);
  feed(t, kMax - 2);
  take_hold(t);
  TW_CHECK(feed(t, kMax).pair);
  TW_CHECK(t.take(kMax, kDone, r) == TW_OK);  // saturated, so it cannot be late
  TW_CHECK(r.target == kMax);

  Schedule u(2, 0, 1);
  feed(u, kMin);
  take_hold(u);
  TW_CHECK(feed(u, kMin + 2).pair);
  TW_CHECK(u.take(kMin + 2, 0, r) == TW_NOT_READY);
  TW_CHECK(u.take(kMin + 3, kDone, r) == TW_HOLD && r.reason == TW_REASON_LATE);
}

void test_deadline() {
  // Target 50 + 1000, deadline 1070.
  Result r;
  for (const bool ready : {false, true}) {
    Schedule s(100, 1000, 20);
    feed(s, 0);
    take_hold(s);
    feed(s, 100);
    const uint64_t completed = ready ? kDone : 0;
    TW_CHECK(s.take(1070, completed, r) == (ready ? TW_OK : TW_NOT_READY));
    if (ready) {
      TW_CHECK(r.target == 1050);
      continue;
    }
    TW_CHECK(s.take(kMin, completed, r) == TW_NOT_READY);
    TW_CHECK(s.take(1071, completed, r) == TW_HOLD);
    TW_CHECK(r.reason == TW_REASON_LATE && r.a_id == 0 && r.b_id == 100 && r.target == 1050);
    TW_CHECK(s.take(1071, completed, r) == TW_EMPTY);
    TW_CHECK(s.stats().holds[TW_REASON_LATE] == 1 && s.stats().delivered == 0);
  }
  // Ready, but taken too late.
  Schedule s(100, 1000, 20);
  feed(s, 0);
  take_hold(s);
  feed(s, 100);
  TW_CHECK(s.take(1071, kDone, r) == TW_HOLD && r.reason == TW_REASON_LATE);
  TW_CHECK(!s.any_taken());
  // The dropped outputs come back: more pairs than outputs.
  for (int i = 2; i < 2 + 2 * kOutputs; ++i) {
    TW_CHECK(feed(s, i * 100).pair);
    TW_CHECK(s.take(kMax, kDone, r) == TW_HOLD);
  }
}

void test_busy() {
  Result r;
  Schedule s(100, 1000, 20);
  feed(s, 0, 0);                                           // value 1
  const Schedule::Accepted pair = feed(s, 100, 0);         // copy 2, pair 3
  TW_CHECK(pair.pair);
  const Schedule::Accepted third = feed(s, 200, 2);        // copy 4; the pair is in flight
  TW_CHECK(third.slot >= 0 && !third.pair);
  TW_CHECK(third.slot != pair.slot && third.slot != pair.a_slot);
  TW_CHECK(take_hold(s) == TW_REASON_FIRST);
  TW_CHECK(s.take(0, 2, r) == TW_NOT_READY);               // in order: not the busy one first
  const Schedule::Accepted fourth = feed(s, 300, 2);       // copy 5
  TW_CHECK(fourth.slot >= 0 && !fourth.pair);
  // Nothing is free: refused, and the next pair starts at the fourth picture.
  TW_CHECK(feed(s, 400, 2).status == TW_FULL);
  TW_CHECK(s.stats().full == 1);
  TW_CHECK(s.take(0, 3, r) == TW_OK && r.b_id == 100 && r.value == 3);
  TW_CHECK(take_hold(s) == TW_REASON_BUSY);
  TW_CHECK(take_hold(s) == TW_REASON_BUSY);
  const Schedule::Accepted fifth = feed(s, 400, 3);
  TW_CHECK(fifth.pair && fifth.a_slot == fourth.slot);
  TW_CHECK(fifth.output != pair.output);                   // that one is with the host
  TW_CHECK(s.take(0, kDone, r) == TW_OK && r.a_id == 300);

  // A discontinuity on a picture refused for lack of room is remembered too.
  Schedule t(100, 1000, 20);
  for (int i = 0; i < 4; ++i) feed(t, i * 100, 0);
  TW_CHECK(feed(t, 400, 0, true).status == TW_FULL);
  while (t.take(0, kDone, r) != TW_EMPTY) t.give_back(r.token);
  TW_CHECK(!feed(t, 410).pair);
  TW_CHECK(take_hold(t) == TW_REASON_DISCONTINUITY);
}

void test_outputs() {
  // The host keeps every output.
  Result r;
  Schedule s(100, 1000, 20);
  std::vector<Result> kept;
  feed(s, 0);
  take_hold(s);
  for (int i = 1; i <= kOutputs; ++i) {
    TW_CHECK(feed(s, i * 100).pair);
    TW_CHECK(s.take(0, kDone, r) == TW_OK);
    for (const Result& k : kept) TW_CHECK(k.output != r.output && k.token != r.token);
    kept.push_back(r);
  }
  TW_CHECK(!feed(s, 400).pair);
  TW_CHECK(take_hold(s) == TW_REASON_BUSY);

  TW_CHECK(s.give_back(0) < 0);
  TW_CHECK(s.give_back(999) < 0);
  TW_CHECK(s.give_back(kept[1].token) == kept[1].output);
  TW_CHECK(s.give_back(kept[1].token) < 0);  // twice
  const Schedule::Accepted again = feed(s, 500);
  TW_CHECK(again.pair && again.output == kept[1].output);
  TW_CHECK(s.give_back(kept[1].token) < 0);  // still not taken again
  TW_CHECK(s.take(0, kDone, r) == TW_OK && r.output == kept[1].output);
  TW_CHECK(s.give_back(kept[1].token) < 0);  // a token of an earlier take
  TW_CHECK(s.give_back(r.token) >= 0);

  // An output without a pending consumer fence goes first; otherwise the one free the longest.
  TW_CHECK(s.give_back(kept[0].token) >= 0);
  TW_CHECK(s.give_back(kept[2].token) >= 0);
  Schedule t = s;
  const uint32_t only_last = 1u << kept[2].output;
  TW_CHECK(s.accept(600, 1, false, false, kDone, only_last).output == kept[2].output);
  TW_CHECK(t.accept(600, 1, false, false, kDone, 0).output == kept[1].output);
}

void test_engine_hold() {
  Result r;
  Schedule s(100, 1000, 20);
  feed(s, 0, 0);
  take_hold(s);
  for (int i = 1; i <= 2 * kOutputs; ++i) {  // the output is not lost
    const Schedule::Accepted a = s.accept(i * 100, 1, false, false, kDone, kAllFree);
    TW_CHECK(a.pair);
    s.engine_hold();
    TW_CHECK(s.take(kMax, kDone, r) == TW_HOLD && r.reason == TW_REASON_ENGINE);
  }
  TW_CHECK(s.stats().pairs == 0 && s.stats().holds[TW_REASON_ENGINE] == 2 * kOutputs);
  // Nothing is in flight after it, even when the copy is not finished.
  Schedule t(100, 1000, 20);
  feed(t, 0, 0);
  TW_CHECK(t.accept(100, 1, false, false, 0, kAllFree).pair);
  t.engine_hold();
  TW_CHECK(t.accept(200, 2, false, false, 0, kAllFree).pair);
}

// What an external engine is told: is A the end of its history?
void test_history() {
  const auto is = [](const Schedule::Accepted& a, bool contiguous) {
    return a.pair && a.contiguous == contiguous;
  };
  Schedule s(100, 1000, 20);
  TW_CHECK(!feed(s, 0).pair);
  TW_CHECK(is(feed(s, 100), false));  // the first pair
  Result r;
  TW_CHECK(s.take(0, kDone, r) == TW_HOLD);
  const auto drop = [&] {
    while (s.take(kMax, kDone, r) != TW_EMPTY) {
    }
  };
  drop();
  TW_CHECK(is(feed(s, 200), true));
  drop();
  feed(s, 250, kDone, false, true);  // a repeat changes nothing
  feed(s, 150);                      // nor does a refused picture
  TW_CHECK(is(feed(s, 300), true));
  drop();
  TW_CHECK(!feed(s, 400, 0).pair);  // busy
  drop();
  TW_CHECK(!feed(s, 500, 0).pair);
  drop();
  TW_CHECK(is(feed(s, 600), false));
  drop();
  TW_CHECK(is(feed(s, 700), true));
  drop();
  TW_CHECK(!feed(s, 800, kDone, true).pair);  // discontinuity
  drop();
  TW_CHECK(is(feed(s, 900), false));
  drop();
  TW_CHECK(!feed(s, 1100).pair);  // gap
  drop();
  TW_CHECK(is(feed(s, 1200), false));
  drop();
  TW_CHECK(!feed(s, 1400).pair);  // a gap again
  drop();
  TW_CHECK(is(s.accept(1500, 1, false, false, kDone, kAllFree), false));
  s.engine_hold();
  drop();
  TW_CHECK(is(s.accept(1600, 1, false, false, kDone, kAllFree), true));
  const uint64_t value = s.engine_hold_submitted();
  drop();
  TW_CHECK(!s.accept(1700, 1, false, false, value - 1, kAllFree).pair);  // still in flight
  drop();
  TW_CHECK(is(s.accept(1800, 1, false, false, value, kAllFree), false));
  s.engine_hold();
  drop();
  TW_CHECK(is(s.accept(1900, 1, false, false, value, kAllFree), true));
}

void test_results_full() {
  Result r;
  Schedule s(1, 0, 20);
  for (int i = 0; i < kMaxResults; ++i) TW_CHECK(feed(s, i * 10).status == TW_OK);
  TW_CHECK(feed(s, 10000).status == TW_FULL);
  TW_CHECK(s.stats().waiting == kMaxResults && s.stats().full == 1);
  for (int i = 0; i < kMaxResults; ++i) {
    TW_CHECK(s.take(0, kDone, r) == TW_HOLD && r.b_id == static_cast<uint64_t>(i * 10));
  }
  TW_CHECK(s.take(0, kDone, r) == TW_EMPTY);
  TW_CHECK(feed(s, 10000).status == TW_OK);
}

// A second, plain implementation of the rules: a GPU that finishes its work in order and at
// random moments, the content of each texture, and the results that must come out.
class Model {
 public:
  explicit Model(uint32_t seed) : random_(seed), schedule_(kInterval, kDelay, kMargin) {}

  void run(int steps) {
    for (int i = 0; i < steps; ++i) {
      // Phases in which the host does not take, or the GPU does not move, reach the limits.
      if (i % 400 == 0) phase_ = pick(4);
      const int what = pick(10);
      if (what < 4) feed();
      else if (what < 7 && phase_ != 1) take();
      else if (what == 7 && phase_ != 2) give_back();
      else if (phase_ != 3 || pick(20) == 0) advance_gpu();
      check_counters();
    }
    phase_ = 0;
    while (!work_.empty()) advance_gpu();
    while (!expected_.empty()) take();
    Result r;
    TW_CHECK(schedule_.take(0, completed_, r) == TW_EMPTY);
    while (!taken_.empty()) give_back();
    check_counters();
  }

  uint64_t seen[TW_REASON_COUNT] = {};
  uint64_t full = 0;
  uint64_t bad_order = 0;
  uint64_t next = 0;
  uint64_t restarts = 0;

 private:
  static constexpr int64_t kInterval = 101;
  static constexpr int64_t kDelay = 120;
  static constexpr int64_t kMargin = 7;

  struct Work {
    uint64_t value;
    int slots[2];  // ring textures it touches
    int output;
    bool pair;
  };
  struct Expected {
    tw_reason reason;
    uint64_t a, b;
    int64_t target;
    uint64_t value;
    int output;
  };
  struct Taken {
    uint64_t token;
    int output;
  };

  int pick(int n) { return static_cast<int>(random_() % static_cast<uint32_t>(n)); }

  bool slot_in_use(int slot) const {
    for (const Work& w : work_) {
      if (w.slots[0] == slot || w.slots[1] == slot) return true;
    }
    return false;
  }
  bool pair_in_flight() const {
    for (const Work& w : work_) {
      if (w.pair) return true;
    }
    return false;
  }
  // With the host, or holding a tween nobody took yet.
  bool output_referenced(int output) const {
    for (const Taken& t : taken_) {
      if (t.output == output) return true;
    }
    for (const Expected& e : expected_) {
      if (e.reason == TW_REASON_NONE && e.output == output) return true;
    }
    return false;
  }

  void feed() {
    const bool repeat = pick(12) == 0;
    const bool discontinuity = !repeat && pick(25) == 0;
    int64_t time = time_;
    const int kind = pick(12);
    if (kind == 0) time -= pick(50);
    else if (kind == 1) time += 151;  // exactly 1.5x, rounded down
    else if (kind == 2) time += 152;
    else time += 90 + pick(20);
    const uint64_t id = ++next_id_;
    const uint32_t done = random_() & kAllFree;

    tw_status status = TW_OK;
    bool room = false;
    for (int i = 0; i < kRing; ++i) room = room || (i != slot_ && !slot_in_use(i));
    if (repeat) {
      ++repeats_;
    } else {
      cut_ = cut_ || discontinuity;
      if (has_history_ && time <= time_) {
        status = TW_BAD_ORDER;
        ++bad_order;
      } else if (!room || expected_.size() == static_cast<size_t>(kMaxResults)) {
        status = TW_FULL;
        ++full;
      }
    }

    const Schedule::Accepted a =
        schedule_.accept(time, id, discontinuity, repeat, completed_, done);
    TW_CHECK(a.status == status);
    if (repeat || status != TW_OK) {
      TW_CHECK(a.slot < 0 && !a.pair);
      return;
    }
    ++accepted_;
    TW_CHECK(a.slot >= 0 && a.slot < kRing && a.slot != slot_ && !slot_in_use(a.slot));
    TW_CHECK(a.copy_value > last_value_);
    last_value_ = a.copy_value;

    uint32_t usable = 0;
    for (int i = 0; i < kOutputs; ++i) {
      bool writing = false;
      for (const Work& w : work_) writing = writing || (w.pair && w.output == i);
      if (!output_referenced(i) && !writing) usable |= 1u << i;
    }
    Expected e = {TW_REASON_NONE, 0, id, 0, 0, -1};
    if (has_history_) {
      e.a = id_;
      e.target = time_ + (time - time_) / 2 + kDelay;
    }
    if (!has_history_) e.reason = TW_REASON_FIRST;
    else if (cut_) e.reason = TW_REASON_DISCONTINUITY;
    else if (2 * (time - time_) > 3 * kInterval) e.reason = TW_REASON_GAP;
    else if (pair_in_flight() || usable == 0) e.reason = TW_REASON_BUSY;
    TW_CHECK(a.pair == (e.reason == TW_REASON_NONE));

    content_[a.slot] = id;
    work_.push_back({a.copy_value, {a.slot, -1}, -1, false});
    if (a.pair) {
      TW_CHECK(a.output >= 0 && (usable >> a.output & 1u) != 0);
      if ((usable & done) != 0) TW_CHECK((done >> a.output & 1u) != 0);
      TW_CHECK(a.a_slot == slot_ && content_[a.a_slot] == id_);
      // What an external engine is told about its history, from the list of what came after it.
      TW_CHECK(a.contiguous == (generated_ && since_.empty()));
      ++(a.contiguous ? next : restarts);
      const int hold = pick(16);
      if (hold == 0) {
        schedule_.engine_hold();
        e.reason = TW_REASON_ENGINE;
      } else if (hold == 1) {
        const uint64_t value = schedule_.engine_hold_submitted();
        TW_CHECK(value > last_value_);
        last_value_ = value;
        e.reason = TW_REASON_ENGINE;
        work_.push_back({value, {a.a_slot, a.slot}, -1, true});
      } else {
        e.value = schedule_.start_pair();
        e.output = a.output;
        TW_CHECK(e.value > last_value_);
        last_value_ = e.value;
        ++pairs_;
        work_.push_back({e.value, {a.a_slot, a.slot}, a.output, true});
      }
    }
    if (e.reason != TW_REASON_NONE) ++seen[e.reason];
    if (!a.pair) {
      since_.push_back(e.reason);
    } else {
      generated_ = true;
      since_.clear();
    }
    expected_.push_back(e);

    has_history_ = true;
    cut_ = false;
    time_ = time;
    id_ = id;
    slot_ = a.slot;
  }

  void take() {
    Result r;
    if (expected_.empty()) {
      TW_CHECK(schedule_.take(0, completed_, r) == TW_EMPTY);
      return;
    }
    const Expected e = expected_.front();
    // Around the deadline, in particular exactly at it and one after.
    const int64_t now = e.target + kMargin + pick(4) - (pick(4) == 0 ? 0 : 2);
    tw_status status = TW_HOLD;
    tw_reason reason = e.reason;
    if (e.reason == TW_REASON_NONE) {
      if (now > e.target + kMargin) reason = TW_REASON_LATE;
      else if (e.value > completed_) status = TW_NOT_READY;
      else status = TW_OK;
    }
    TW_CHECK(schedule_.take(now, completed_, r) == status);
    if (status == TW_NOT_READY) return;
    TW_CHECK(r.reason == reason && r.a_id == e.a && r.b_id == e.b && r.target == e.target);
    if (status == TW_OK) {
      TW_CHECK(r.output == e.output && r.value == e.value);
      taken_.push_back({r.token, r.output});
      ++delivered_;
    } else if (reason == TW_REASON_LATE) {
      ++seen[TW_REASON_LATE];
    }
    expected_.pop_front();
  }

  void give_back() {
    if (taken_.empty()) {
      TW_CHECK(schedule_.give_back(1) < 0);  // nothing is taken
      return;
    }
    const size_t i = static_cast<size_t>(pick(static_cast<int>(taken_.size())));
    const Taken t = taken_[i];
    taken_.erase(taken_.begin() + static_cast<std::ptrdiff_t>(i));
    TW_CHECK(schedule_.give_back(t.token) == t.output);
    TW_CHECK(schedule_.give_back(t.token) < 0);
  }

  void advance_gpu() {
    if (work_.empty()) return;
    completed_ = work_.front().value;
    work_.pop_front();
  }

  void check_counters() {
    const tw_stats s = schedule_.stats();
    TW_CHECK(s.accepted == accepted_ && s.repeats == repeats_ && s.bad_order == bad_order);
    TW_CHECK(s.full == full && s.pairs == pairs_ && s.delivered == delivered_);
    TW_CHECK(s.waiting == expected_.size());
    uint64_t holds = 0;
    uint64_t waiting_tweens = 0;
    for (int i = 0; i < TW_REASON_COUNT; ++i) {
      TW_CHECK(s.holds[i] == seen[i]);
      holds += s.holds[i];
    }
    for (const Expected& e : expected_) waiting_tweens += e.reason == TW_REASON_NONE ? 1 : 0;
    TW_CHECK(s.accepted == holds + s.delivered + waiting_tweens);
    TW_CHECK(s.pairs == s.delivered + s.holds[TW_REASON_LATE] + waiting_tweens);
    TW_CHECK(schedule_.any_taken() == !taken_.empty());
  }

  std::mt19937 random_;
  Schedule schedule_;
  int phase_ = 0;
  bool has_history_ = false;
  bool cut_ = false;
  bool generated_ = false;         // a pair was
  std::vector<tw_reason> since_;   // what the pictures after the last such pair gave
  int64_t time_ = 0;
  uint64_t id_ = 0;
  int slot_ = -1;
  uint64_t next_id_ = 0;
  uint64_t last_value_ = 0;
  uint64_t completed_ = 0;
  uint64_t content_[kRing] = {};
  std::deque<Work> work_;
  std::deque<Expected> expected_;
  std::vector<Taken> taken_;
  uint64_t accepted_ = 0, repeats_ = 0, pairs_ = 0, delivered_ = 0;
};

void test_model() {
  uint64_t seen[TW_REASON_COUNT] = {};
  uint64_t full = 0;
  uint64_t bad_order = 0;
  uint64_t next = 0;
  uint64_t restarts = 0;
  for (uint32_t seed = 1; seed <= 100; ++seed) {
    Model model(seed);
    model.run(4000);
    for (int i = 0; i < TW_REASON_COUNT; ++i) seen[i] += model.seen[i];
    full += model.full;
    bad_order += model.bad_order;
    next += model.next;
    restarts += model.restarts;
    if (tw_check_detail::failures > 0) {
      std::fprintf(stderr, "model: seed %u\n", seed);
      return;
    }
  }
  // The random walk reached every case.
  for (int i = TW_REASON_FIRST; i < TW_REASON_COUNT; ++i) TW_CHECK(seen[i] >= 100);
  TW_CHECK(full >= 100 && bad_order >= 100 && next >= 100 && restarts >= 100);
}

}  // namespace

int main() {
  test_arithmetic();
  test_memory();
  test_pairs();
  test_extremes();
  test_deadline();
  test_busy();
  test_outputs();
  test_engine_hold();
  test_history();
  test_results_full();
  test_model();
  return TW_CHECK_RESULT();
}
