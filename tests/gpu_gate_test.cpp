#include "gpu_gate.h"

#include <windows.h>

#include <initializer_list>

#include "check.h"

int main() {
  for (const wchar_t* no : {L"", L"0", L"2", L"01", L"11", L"1 ", L" 1", L"+1", L"1\n", L"true",
                            L"yes", L"on"}) {
    TW_CHECK(!tw::gpu_allowed(no));
    SetEnvironmentVariableW(tw::kAllowGpuVariable, no);
    TW_CHECK(!tw::gpu_allowed());
  }
  TW_CHECK(!tw::gpu_allowed(nullptr));
  SetEnvironmentVariableW(tw::kAllowGpuVariable, nullptr);
  TW_CHECK(!tw::gpu_allowed());
  SetEnvironmentVariableW(tw::kAllowGpuVariable, L"1111111111111111");
  TW_CHECK(!tw::gpu_allowed());
  SetEnvironmentVariableW(tw::kAllowGpuVariable, L"1");
  TW_CHECK(tw::gpu_allowed());
  return TW_CHECK_RESULT();
}
