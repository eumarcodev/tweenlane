#ifndef TWEENLANE_CORE_SCHEDULE_H
#define TWEENLANE_CORE_SCHEDULE_H

// The rules of a session: pairs, slots, deadline and order of the results. No Direct3D calls, so
// it can be unit tested. `completed` is always the value the fence of the session has reached.

#include <cstdint>

#include "tweenlane/tweenlane.h"

namespace tw {

inline constexpr int kRing = 4;
inline constexpr int kOutputs = 3;
inline constexpr int kMaxResults = 64;

// None of these overflows. `later` must be greater than `earlier`.
uint64_t gap_ns(int64_t earlier, int64_t later);
bool gap_too_long(uint64_t gap, int64_t interval);      // gap > 1.5 * interval, exactly
int64_t add_saturated(int64_t time, int64_t duration);  // duration >= 0
int64_t middle_ns(int64_t earlier, int64_t later);      // rounded down

// The memory rules: at most 1.0 GB, and at most 90 % of what is left of the budget.
bool memory_allowed(uint64_t size, uint64_t budget, uint64_t usage);

struct Result {
  tw_reason reason = TW_REASON_NONE;  // NONE: a tween, in `output`
  uint64_t a_id = 0;
  uint64_t b_id = 0;
  int64_t target = 0;
  int64_t deadline = 0;
  uint64_t value = 0;  // fence value of the tween
  int output = -1;
  int timed = -1;      // set when taken: the output its finished work wrote, also for a late one
  uint64_t token = 0;  // set when taken
};

class Schedule {
 public:
  Schedule(int64_t interval, int64_t delay, int64_t margin);

  struct Accepted {
    tw_status status = TW_FAILED;  // TW_OK, TW_BAD_ORDER or TW_FULL
    int slot = -1;                 // where to copy the picture; -1 means it is not used
    uint64_t copy_value = 0;       // the caller signals it after the copy
    bool pair = false;             // the caller must call start_pair() or engine_hold() next
    int a_slot = -1;
    int output = -1;
    bool contiguous = false;  // see ExternalPair; only with `pair`
  };
  // `consumer_done`: bit n says that output n has no consumer fence pending. Such outputs are used
  // first; a free one whose fence is pending is used as well (the GPU waits on that fence).
  Accepted accept(int64_t time, uint64_t id, bool discontinuity, bool repeat, uint64_t completed,
                  uint32_t consumer_done);
  // The pair of the last accept() goes to the GPU. Returns the value to signal after it.
  uint64_t start_pair();
  // The engine does not want the pair of the last accept().
  void engine_hold();
  // The same, but GPU work that uses its two slots was submitted. Returns the value to signal after
  // that work. No other pair starts before it.
  uint64_t engine_hold_submitted();

  // TW_OK, TW_HOLD, TW_NOT_READY or TW_EMPTY.
  tw_status take(int64_t now, uint64_t completed, Result& out);

  // The output the token was taken for, now free. -1: not taken, or already given back.
  int give_back(uint64_t token);

  bool any_taken() const;
  tw_stats stats() const;

 private:
  struct Output {
    enum class State { free, busy, taken } state = State::free;
    uint64_t token = 0;
    uint64_t freed = 0;  // order in which it became free
  };
  int free_slot(uint64_t completed) const;
  int free_output(uint32_t consumer_done) const;
  void release_output(int index);
  Result& newest() { return results_[(head_ + count_ - 1) % kMaxResults]; }

  int64_t interval_, delay_, margin_;

  bool has_history_ = false;
  bool discontinuity_pending_ = false;
  int64_t last_time_ = 0;
  uint64_t last_id_ = 0;
  int last_slot_ = -1;
  int a_slot_ = -1;  // of the pair that accept() proposed
  bool contiguous_ = false;  // the last picture was the B of a pair that the engine got

  uint64_t last_value_ = 0;
  uint64_t pair_value_ = 0;  // of the newest pair given to the GPU
  uint64_t slot_use_[kRing] = {};
  Output outputs_[kOutputs];
  uint64_t next_token_ = 1;
  uint64_t next_freed_ = 1;

  Result results_[kMaxResults];
  int head_ = 0;
  int count_ = 0;
  tw_stats stats_ = {};
};

}  // namespace tw

#endif  // TWEENLANE_CORE_SCHEDULE_H
