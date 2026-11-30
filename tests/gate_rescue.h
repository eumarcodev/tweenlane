#ifndef TWEENLANE_TESTS_GATE_RESCUE_H
#define TWEENLANE_TESTS_GATE_RESCUE_H

// For a call that must return before the gate of its picture opens. If it waits for the gate instead,
// nobody would ever open it: after `ms` a second thread does, so that the test fails and nothing hangs. A
// call that returns in time never sees it, so what the test proves does not change.

#include <d3d12.h>
#include <windows.h>

#include <cstdint>
#include <thread>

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

}  // namespace tw

#endif  // TWEENLANE_TESTS_GATE_RESCUE_H
