// A DLL with the two functions of the AMF runtime and nothing behind them. FAKE_VERSION and FAKE_RESULT say
// what they answer.

#include <core/Factory.h>
#include <core/Version.h>

extern "C" __declspec(dllexport) AMF_RESULT AMF_CDECL_CALL AMFQueryVersion(amf_uint64* version) {
  *version = FAKE_VERSION;
  return AMF_OK;
}

extern "C" __declspec(dllexport) AMF_RESULT AMF_CDECL_CALL AMFInit(amf_uint64,
                                                                   amf::AMFFactory** factory) {
  static int nothing[16];  // never used as a factory: no device is ever given to it
  *factory = reinterpret_cast<amf::AMFFactory*>(nothing);
  return FAKE_RESULT;
}
