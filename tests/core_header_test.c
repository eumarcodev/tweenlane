/* The public header must compile as C, alone and before d3d12.h. */
#include "tweenlane/tweenlane.h"

#pragma warning(push)
#pragma warning(disable : 4201) /* unnamed unions, in the Windows SDK itself */
#include <d3d12.h>
#pragma warning(pop)

int main(void) {
  return tw_open(0, 0) == TW_BAD_ARGUMENT && tw_version()[0] != '\0' ? 0 : 1;
}
