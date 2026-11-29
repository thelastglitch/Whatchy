// Build time stamp for setting the clock on the first boot after flashing.
// tools/flash.sh writes buildstamp.h (not tracked by git) right before
// building; without it the stamp is 0 and the clock is not touched.
#include <stdint.h>
#if __has_include("buildstamp.h")
#include "buildstamp.h"
#else
#define BUILD_STAMP 0
#define BUILD_TZ 0
#endif
extern const int64_t BUILD_LOCAL_EPOCH = BUILD_STAMP;
extern const int16_t BUILD_TZ_MINUTES = BUILD_TZ;
