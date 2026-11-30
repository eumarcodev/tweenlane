#ifndef TWEENLANE_TOOLS_COMMON_GPU_GATE_H
#define TWEENLANE_TOOLS_COMMON_GPU_GATE_H

// Tests and tools touch a real GPU only when the person at the PC said so, in this shell: a fault
// there can reset the driver and take every other program of the PC with it.

namespace tw {

inline constexpr wchar_t kAllowGpuVariable[] = L"TWEENLANE_ALLOW_GPU";
// Distinct from the codes of the tests (0 to 9), of tw-bench (0 to 22) and of tw-guard (240 to 243).
inline constexpr int kExitGpuNotAllowed = 23;

// `value` is that of the variable, null when it is not set. Only exactly "1" allows.
bool gpu_allowed(const wchar_t* value);

// Reads the environment. When it refuses, says why on stderr.
bool gpu_allowed();

}  // namespace tw

#endif  // TWEENLANE_TOOLS_COMMON_GPU_GATE_H
