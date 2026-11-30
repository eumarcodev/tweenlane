#include <cstdio>
#include <string>
#include <vector>

#include "win_process.h"
#include "synth.h"

int wmain(int argc, wchar_t** argv) {
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) {
    const auto utf8 = tw::wide_to_utf8(argv[i]);
    if (!utf8) {
      std::fprintf(stderr, "tw-synth: an argument is not valid UTF-16\n");
      return 2;
    }
    args.push_back(*utf8);
  }
  tw::synth::Options options;
  std::string err;
  if (!tw::synth::parse_args(args, options, err)) {
    std::fprintf(stderr, "tw-synth: %s\n\n%s", err.c_str(), tw::synth::usage().c_str());
    return 2;
  }
  if (options.help) {
    std::fputs(tw::synth::usage().c_str(), stdout);
    return 0;
  }
  const int rc = tw::synth::run(options, err, nullptr);
  if (rc != 0) std::fprintf(stderr, "tw-synth: %s\n", err.c_str());
  return rc;
}
