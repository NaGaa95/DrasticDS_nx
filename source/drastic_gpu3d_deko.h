#ifndef DRASTIC_NX_GPU3D_DEKO_H
#define DRASTIC_NX_GPU3D_DEKO_H

#include <deko3d.h>

#include "drastic_gpu3d.h"

/* The frames that can be on their way to the GPU at the same time. */
#define GPU3D_DEKO_SLOTS 2u

bool drastic_gpu3d_deko_init(DkDevice device);
/* While the queue is idle. */
void drastic_gpu3d_deko_shutdown(void);

/* The slot's earlier commands are done. Adds command memory of its own, and
 * changes all of the graphics state. base: the core's pictures of both screens.
 * screens: the finished pictures, NULL where the core's is to be shown.
 * Whenever the scale changes the queue has to be idle, and the screens are
 * other ones from then on. */
bool drastic_gpu3d_deko_draw(DkCmdBuf commands, unsigned slot, const Gpu3dFrame *frame,
                             const DkImageView base[2], unsigned scale, const DkImage *screens[2]);

#endif
