// Which AMF runtimes stay loaded. Only with the fake DLLs next to it: no driver, no device.
// Usage: amf_runtime_test <good dll> <old dll> <failing dll>

#include <windows.h>

#include "check.h"
#include "engines/amf.h"

int wmain(int argc, wchar_t** argv) {
  if (argc != 4) return 2;
  TW_CHECK(tw::probe_amf_runtime(argv[1]) == TW_OK);
  TW_CHECK(GetModuleHandleW(argv[1]) != nullptr);  // for the life of the process
  TW_CHECK(tw::probe_amf_runtime(argv[2]) == TW_UNSUPPORTED);
  TW_CHECK(GetModuleHandleW(argv[2]) == nullptr);  // nothing in it was started
  TW_CHECK(tw::probe_amf_runtime(argv[3]) == TW_UNSUPPORTED);
  TW_CHECK(GetModuleHandleW(argv[3]) != nullptr);  // AMFInit was called
  TW_CHECK(tw::amf_version().empty());             // a probe is not the runtime of the sessions
  TW_CHECK(GetModuleHandleW(L"amfrt64.dll") == nullptr);
  return TW_CHECK_RESULT();
}
