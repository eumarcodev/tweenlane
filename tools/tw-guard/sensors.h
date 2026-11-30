#ifndef TWEENLANE_TOOLS_TW_GUARD_SENSORS_H
#define TWEENLANE_TOOLS_TW_GUARD_SENSORS_H

#include <string>
#include <vector>

#include <windows.h>

#include <pdh.h>

#include "decision.h"

namespace tw::guard {

class Sensors {
 public:
  virtual ~Sensors() = default;
  virtual Reading read() = 0;
};

// The real counters of this machine. Creates no D3D device.
class SystemSensors : public Sensors {
 public:
  explicit SystemSensors(bool with_vram);
  ~SystemSensors() override;
  SystemSensors(const SystemSensors&) = delete;
  SystemSensors& operator=(const SystemSensors&) = delete;

  Reading read() override;

 private:
  std::optional<uint64_t> read_vram();

  PDH_HQUERY query_ = nullptr;
  PDH_HCOUNTER counter_ = nullptr;
  uint64_t vram_total_ = 0;
  std::wstring instance_prefix_;
  std::vector<uint64_t> buffer_;  // uint64_t only for its alignment
};

// Tests only: a text file with three numbers in MB (committed, RAM, VRAM). Anything that is not a
// number, such as "x", is an unreadable sensor.
class FileSensors : public Sensors {
 public:
  explicit FileSensors(std::wstring path) : path_(std::move(path)) {}
  Reading read() override;

 private:
  std::wstring path_;
};

}  // namespace tw::guard

#endif  // TWEENLANE_TOOLS_TW_GUARD_SENSORS_H
