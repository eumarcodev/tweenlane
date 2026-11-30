#ifndef TWEENLANE_TOOLS_TW_BENCH_VRAM_H
#define TWEENLANE_TOOLS_TW_BENCH_VRAM_H

// The safety thread of a run: memory budget, device removed, hang and the heartbeat of tw-guard.
// It also samples the memory of the process and the use of the GPU by the whole PC.

#include <windows.h>

#include <pdh.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "bench_gpu.h"
#include "win_process.h"

namespace tw::bench {

// Above 90 % of the budget, exactly. No budget at all is over.
bool over_budget(uint64_t usage, uint64_t budget);

// "pid_4_luid_0x00000000_0x0000F4A2_phys_0_eng_3_engtype_VideoDecode": the engine ("VideoDecode",
// 3) if it is of that adapter, an empty type otherwise.
struct EngineId {
  std::wstring type;
  std::wstring number;
};
EngineId parse_engine_instance(std::wstring_view instance, const LUID& luid);

// Use of each engine of one adapter, all the processes of the PC together, in percent.
class GpuUse {
 public:
  explicit GpuUse(const LUID& luid);
  ~GpuUse();
  GpuUse(const GpuUse&) = delete;
  GpuUse& operator=(const GpuUse&) = delete;

  void restart();  // the average begins now
  void sample();   // adds the interval since the last call
  // "engines": the average of each one; "by_type": the busiest engine of each type.
  void write(Json& json) const;

 private:
  bool collect() { return counter_ != nullptr && PdhCollectQueryData(query_) == ERROR_SUCCESS; }

  LUID luid_;
  PDH_HQUERY query_ = nullptr;
  PDH_HCOUNTER counter_ = nullptr;
  std::vector<uint64_t> buffer_;  // uint64_t only for its alignment
  std::map<std::string, double> sums_;
  int samples_ = 0;
};

class Monitor {
 public:
  Monitor(const Gpu& gpu, const RunOptions& options);
  ~Monitor();
  Monitor(const Monitor&) = delete;
  Monitor& operator=(const Monitor&) = delete;

  // The run is alive. Called by the thread that does the work.
  void beat();

  // Ends the process with kExitOverBudget if `extra` more bytes would be over the budget.
  void check_budget(uint64_t extra) const;

  // Averages the use of the GPU for a second, calling beat().
  void measure_before();

  // What is sampled between the two calls is the measured part.
  void begin_measuring() { measuring_ = true; }
  void end_measuring() { measuring_ = false; }

  // Stops the thread. Then the results may be read.
  void stop();
  // `session_bytes`: the session and what its engine allocated by itself.
  void write_vram(Json& json, uint64_t session_bytes) const;
  void write_gpu_use(Json& json) const;

 private:
  void loop();

  const Gpu& gpu_;
  uint64_t test_budget_;
  Handle guard_event_;
  Handle stop_event_;
  std::atomic<uint64_t> last_beat_;
  std::atomic<bool> measuring_ = false;
  std::atomic<uint64_t> peak_ = 0;
  uint64_t budget_ = 0;  // the smallest one seen
  std::vector<int64_t> steady_;
  GpuUse before_;
  GpuUse during_;
  std::thread thread_;
};

}  // namespace tw::bench

#endif  // TWEENLANE_TOOLS_TW_BENCH_VRAM_H
