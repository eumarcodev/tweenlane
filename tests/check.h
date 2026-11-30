#ifndef TWEENLANE_TESTS_CHECK_H
#define TWEENLANE_TESTS_CHECK_H

// Tiny check macros. A failed check prints file:line and the test goes on.
// End main() with `return TW_CHECK_RESULT();`: the exit code is 0 only if no check failed.

#include <cstdio>

namespace tw_check_detail {
inline int checks = 0;
inline int failures = 0;
}  // namespace tw_check_detail

#define TW_CHECK(cond)                                                              \
  do {                                                                              \
    ++tw_check_detail::checks;                                                      \
    if (!(cond)) {                                                                  \
      ++tw_check_detail::failures;                                                  \
      std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                               \
  } while (false)

inline int TW_CHECK_RESULT() {
  std::printf("%d checks, %d failed\n", tw_check_detail::checks, tw_check_detail::failures);
  return tw_check_detail::failures == 0 ? 0 : 1;
}

#endif  // TWEENLANE_TESTS_CHECK_H
