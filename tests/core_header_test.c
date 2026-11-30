/* The public header must compile as C, alone and before d3d12.h. */
#include "tweenlane/tweenlane.h"

#include <stddef.h>

#pragma warning(push)
#pragma warning(disable : 4201) /* unnamed unions, in the Windows SDK itself */
#include <d3d12.h>
#pragma warning(pop)

/* The layout is part of the interface: a wrong one does not compile. */
typedef char tween_size[sizeof(tw_tween) == 72 ? 1 : -1];
typedef char tween_gpu_ns[offsetof(tw_tween, gpu_ns) == 64 ? 1 : -1];

int main(void) {
  return tw_open(0, 0) == TW_BAD_ARGUMENT && tw_version()[0] != '\0' ? 0 : 1;
}
