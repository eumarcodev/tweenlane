#include "gpu_gate.h"

#include <windows.h>

#include <cstdio>
#include <cwchar>

namespace tw {

bool gpu_allowed(const wchar_t* value) { return value != nullptr && std::wcscmp(value, L"1") == 0; }

bool gpu_allowed() {
  wchar_t value[8] = {};
  const DWORD size = GetEnvironmentVariableW(kAllowGpuVariable, value, 8);
  if (size > 0 && size < 8 && gpu_allowed(value)) return true;
  std::fputs(
      "refused: this would use a hardware GPU, and the environment variable TWEENLANE_ALLOW_GPU is "
      "not exactly 1\n",
      stderr);
  return false;
}

}  // namespace tw
