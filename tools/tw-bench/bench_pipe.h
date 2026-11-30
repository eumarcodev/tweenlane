#ifndef TWEENLANE_TOOLS_TW_BENCH_BENCH_PIPE_H
#define TWEENLANE_TOOLS_TW_BENCH_BENCH_PIPE_H

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "win_process.h"

namespace tw::bench {

// Runs a program (ffmpeg) and writes to its standard input. The program is in a job that ends with
// this object. A write may block; the monitor of the run ends the process if it never returns.
class PipeWriter {
 public:
  PipeWriter(const std::wstring& program, const std::vector<std::wstring>& args);  // throws
  void write(const void* data, size_t size);                                       // throws

  // Closes the pipe and waits for a clean end, at most 60 s. Throws if there is none.
  void finish(const std::function<void()>& beat);

 private:
  Handle job_, process_, pipe_;
};

}  // namespace tw::bench

#endif  // TWEENLANE_TOOLS_TW_BENCH_BENCH_PIPE_H
