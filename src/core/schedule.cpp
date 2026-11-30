#include "schedule.h"

#include <limits>

namespace tw {

uint64_t gap_ns(int64_t earlier, int64_t later) {
  return static_cast<uint64_t>(later) - static_cast<uint64_t>(earlier);
}

bool gap_too_long(uint64_t gap, int64_t interval) {
  // gap > 3/2 interval, for integers, is the same as gap > floor(3/2 interval).
  const uint64_t n = static_cast<uint64_t>(interval);
  return gap > n + n / 2;
}

int64_t add_saturated(int64_t time, int64_t duration) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
  return time > kMax - duration ? kMax : time + duration;
}

int64_t middle_ns(int64_t earlier, int64_t later) {
  return static_cast<int64_t>(static_cast<uint64_t>(earlier) + gap_ns(earlier, later) / 2);
}

bool memory_allowed(uint64_t size, uint64_t budget, uint64_t usage) {
  constexpr uint64_t kSessionLimit = 1'000'000'000;
  const uint64_t left = budget > usage ? budget - usage : 0;
  const uint64_t tenth = left / 10 + (left % 10 != 0 ? 1 : 0);  // rounded up
  return size <= kSessionLimit && size <= left - tenth;
}

Schedule::Schedule(int64_t interval, int64_t delay, int64_t margin)
    : interval_(interval), delay_(delay), margin_(margin) {
  stats_.size = sizeof(stats_);
}

int Schedule::free_slot(uint64_t completed) const {
  for (int i = 0; i < kRing; ++i) {
    if (!(has_history_ && i == last_slot_) && slot_use_[i] <= completed) return i;
  }
  return -1;
}

int Schedule::free_output(uint32_t consumer_done) const {
  int best = -1;
  bool best_done = false;
  for (int i = 0; i < kOutputs; ++i) {
    if (outputs_[i].state != Output::State::free) continue;
    const bool done = (consumer_done >> i & 1u) != 0;
    if (best < 0 || (done && !best_done) ||
        (done == best_done && outputs_[i].freed < outputs_[best].freed)) {
      best = i;
      best_done = done;
    }
  }
  return best;
}

void Schedule::release_output(int index) {
  outputs_[index].state = Output::State::free;
  outputs_[index].freed = next_freed_++;
}

Schedule::Accepted Schedule::accept(int64_t time, uint64_t id, bool discontinuity, bool repeat,
                                    uint64_t completed, uint32_t consumer_done) {
  Accepted out;
  if (repeat) {
    ++stats_.repeats;
    out.status = TW_OK;
    return out;
  }
  // Remembered even if this picture is refused: the next one must not be paired across a cut.
  discontinuity_pending_ = discontinuity_pending_ || discontinuity;
  if (has_history_ && time <= last_time_) {
    ++stats_.bad_order;
    out.status = TW_BAD_ORDER;
    return out;
  }
  const int slot = free_slot(completed);
  if (slot < 0 || count_ == kMaxResults) {
    ++stats_.full;
    out.status = TW_FULL;
    return out;
  }

  out.status = TW_OK;
  out.slot = slot;
  out.copy_value = ++last_value_;
  slot_use_[slot] = out.copy_value;
  ++stats_.accepted;

  Result result;
  result.b_id = id;
  if (has_history_) {
    result.a_id = last_id_;
    result.target = add_saturated(middle_ns(last_time_, time), delay_);
    result.deadline = add_saturated(result.target, margin_);
  }
  if (!has_history_) {
    result.reason = TW_REASON_FIRST;
  } else if (discontinuity_pending_) {
    result.reason = TW_REASON_DISCONTINUITY;
  } else if (gap_too_long(gap_ns(last_time_, time), interval_)) {
    result.reason = TW_REASON_GAP;
  } else if (pair_value_ > completed) {
    result.reason = TW_REASON_BUSY;
  } else {
    // No pair is in flight, so the GPU has finished writing every output that is free.
    result.output = free_output(consumer_done);
    if (result.output < 0) result.reason = TW_REASON_BUSY;
  }

  if (result.reason == TW_REASON_NONE) {
    outputs_[result.output].state = Output::State::busy;
    out.pair = true;
    out.output = result.output;
    out.a_slot = a_slot_ = last_slot_;
    out.contiguous = contiguous_;
  } else {
    contiguous_ = false;
    ++stats_.holds[result.reason];
  }
  ++count_;
  newest() = result;

  has_history_ = true;
  discontinuity_pending_ = false;
  last_time_ = time;
  last_id_ = id;
  last_slot_ = slot;
  return out;
}

uint64_t Schedule::start_pair() {
  pair_value_ = ++last_value_;
  slot_use_[a_slot_] = pair_value_;
  slot_use_[last_slot_] = pair_value_;
  newest().value = pair_value_;
  ++stats_.pairs;
  contiguous_ = true;
  return pair_value_;
}

void Schedule::engine_hold() {
  Result& result = newest();
  release_output(result.output);
  result.output = -1;
  result.reason = TW_REASON_ENGINE;
  ++stats_.holds[TW_REASON_ENGINE];
  contiguous_ = true;
}

uint64_t Schedule::engine_hold_submitted() {
  engine_hold();
  pair_value_ = ++last_value_;
  slot_use_[a_slot_] = pair_value_;
  slot_use_[last_slot_] = pair_value_;
  return pair_value_;
}

tw_status Schedule::take(int64_t now, uint64_t completed, Result& out) {
  if (count_ == 0) return TW_EMPTY;
  Result& head = results_[head_];
  if (head.reason == TW_REASON_NONE) {
    if (now > head.deadline) {
      // The GPU may still be writing it. accept() gives no output away while it is.
      // The timestamps of a finished one stay valid until the next accept().
      if (head.value <= completed) head.timed = head.output;
      release_output(head.output);
      head.output = -1;
      head.reason = TW_REASON_LATE;
      ++stats_.holds[TW_REASON_LATE];
    } else if (head.value > completed) {
      return TW_NOT_READY;
    } else {
      Output& output = outputs_[head.output];
      output.state = Output::State::taken;
      head.timed = head.output;
      output.token = head.token = next_token_++;
      ++stats_.delivered;
    }
  }
  out = head;
  head_ = (head_ + 1) % kMaxResults;
  --count_;
  return out.reason == TW_REASON_NONE ? TW_OK : TW_HOLD;
}

int Schedule::give_back(uint64_t token) {
  for (int i = 0; i < kOutputs; ++i) {
    if (outputs_[i].state == Output::State::taken && outputs_[i].token == token) {
      release_output(i);
      return i;
    }
  }
  return -1;
}

bool Schedule::any_taken() const {
  for (const Output& output : outputs_) {
    if (output.state == Output::State::taken) return true;
  }
  return false;
}

tw_stats Schedule::stats() const {
  tw_stats out = stats_;
  out.waiting = static_cast<uint32_t>(count_);
  return out;
}

}  // namespace tw
