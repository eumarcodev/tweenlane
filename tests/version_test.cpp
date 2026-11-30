#include <cstring>
#include <string>

#include "check.h"
#include "tweenlane/tweenlane.h"

int main() {
  TW_CHECK(tw_version() != nullptr);
  TW_CHECK(std::strcmp(tw_version(), EXPECTED_VERSION) == 0);

  // The macros and the string agree.
  const std::string from_macros = std::to_string(TWEENLANE_VERSION_MAJOR) + "." +
                                  std::to_string(TWEENLANE_VERSION_MINOR) + "." +
                                  std::to_string(TWEENLANE_VERSION_PATCH);
  TW_CHECK(from_macros == TWEENLANE_VERSION_STRING);
  TW_CHECK(from_macros == tw_version());
  return TW_CHECK_RESULT();
}
