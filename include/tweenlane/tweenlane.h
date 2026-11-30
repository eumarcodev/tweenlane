#ifndef TWEENLANE_TWEENLANE_H
#define TWEENLANE_TWEENLANE_H

#define TWEENLANE_VERSION_MAJOR 0
#define TWEENLANE_VERSION_MINOR 1
#define TWEENLANE_VERSION_PATCH 0
#define TWEENLANE_VERSION_STRING "0.1.0"

#ifdef __cplusplus
extern "C" {
#endif

/* The version of the library that was built, as "major.minor.patch". The string is static. */
const char* tw_version(void);

#ifdef __cplusplus
}
#endif

#endif /* TWEENLANE_TWEENLANE_H */
