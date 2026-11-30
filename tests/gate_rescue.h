#ifndef TWEENLANE_TESTS_GATE_RESCUE_H
#define TWEENLANE_TESTS_GATE_RESCUE_H

// For a call that must return before the gate of its picture opens. If it waits for the gate instead,
// nobody would ever open it: after `ms` a second thread does, so that the test fails and nothing hangs. A
// call that returns in time never sees it, so what the test proves does not change.

#include <d3d12.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <thread>
#include <utility>

namespace tw {

class GateRescue {
 public:
  GateRescue(ID3D12Fence* gate, uint64_t value, DWORD ms)
      : returned_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        thread_([this, gate, value, ms] {
          if (WaitForSingleObject(returned_, ms) == WAIT_OBJECT_0) return;
          gate->Signal(value);
          fired_ = true;
        }) {}
  ~GateRescue() { fired(); }
  GateRescue(const GateRescue&) = delete;
  GateRescue& operator=(const GateRescue&) = delete;

  // The call returned. True: only because the gate was opened for it.
  bool fired() {
    if (thread_.joinable()) {
      SetEvent(returned_);
      thread_.join();
      CloseHandle(returned_);
    }
    return fired_;
  }

 private:
  bool fired_ = false;  // written before the join, read after it
  HANDLE returned_;
  std::thread thread_;  // last: it uses the others
};

// Opens the gate of a picture `delay_ms` after returned(), from another thread. It always opens it: after
// `safety_ms` when nobody calls returned(), and when it goes out of scope, also because of an exception.
class LateOpen {
 public:
  LateOpen(std::function<void()> open, int delay_ms, DWORD safety_ms)
      : returned_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        thread_([this, open = std::move(open), delay_ms, safety_ms] {
          if (WaitForSingleObject(returned_, safety_ms) == WAIT_OBJECT_0) {
            // Not Sleep: it may take a whole tick of the system timer, 15 ms.
            while (Clock::now() < returned_at_ + std::chrono::milliseconds(delay_ms)) {
              std::this_thread::yield();
            }
            opened_ms_ = std::chrono::duration<double, std::milli>(Clock::now() - returned_at_).count();
          }
          open();
        }) {}
  ~LateOpen() {
    if (!thread_.joinable()) return;
    if (!told_) returned();
    join();
  }
  LateOpen(const LateOpen&) = delete;
  LateOpen& operator=(const LateOpen&) = delete;

  // tw_feed returned: the gate opens after the delay. Once.
  void returned() {
    told_ = true;
    returned_at_ = Clock::now();
    SetEvent(returned_);
  }
  // Waits until the gate is open. How long after returned() that was; negative: the safety end opened it.
  // Once.
  double join() {
    thread_.join();
    CloseHandle(returned_);
    return opened_ms_;
  }

 private:
  using Clock = std::chrono::steady_clock;
  bool told_ = false;
  Clock::time_point returned_at_;  // written before the event is set, read after it
  double opened_ms_ = -1;          // written before the join, read after it
  HANDLE returned_;
  std::thread thread_;  // last: it uses the others
};

}  // namespace tw

#endif  // TWEENLANE_TESTS_GATE_RESCUE_H
