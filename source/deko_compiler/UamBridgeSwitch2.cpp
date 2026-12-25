// The Switch 2's shader compiler: uam2rt, from its Mesa SDK.
#include <uam2rt.h>

#include "UamBridge.h"

static_assert(int(UamStage_Vertex) == int(Uam2rtStage_Vertex) && int(UamStage_Fragment) == int(Uam2rtStage_Fragment) &&
              int(UamStage_Compute) == int(Uam2rtStage_Compute));

void* UamCompileGlsl(const char* glsl, int stage, size_t* out_size, char** out_log)
{
  *out_size = 0;
  return uam2rtCompileGlsl(glsl, stage, out_size, out_log, nullptr);
}
