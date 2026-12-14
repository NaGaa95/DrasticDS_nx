#ifndef DRASTIC_NX_FRAME_H
#define DRASTIC_NX_FRAME_H

#include <stdbool.h>

#include "so_util.h"

/* What the port does once per emulated frame, on the core's thread. After
 * core_patch_begin(). */
bool drastic_frame_install(so_module *module);

#endif
