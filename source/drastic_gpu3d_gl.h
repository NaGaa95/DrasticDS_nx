#ifndef DRASTIC_NX_GPU3D_GL_H
#define DRASTIC_NX_GPU3D_GL_H

#include "drastic_gpu3d.h"

#include <GLES3/gl32.h>

/* With the OpenGL ES 3.2 context of the renderer current. */
bool drastic_gpu3d_gl_init(void);
void drastic_gpu3d_gl_shutdown(void);
/* Draws the 3D of a frame and puts the screens together that show it. base:
 * the core's own pictures (top, bottom). Returns the textures in screens, or 0
 * where the core's picture is all there is. Changes the OpenGL state. */
bool drastic_gpu3d_gl_draw(const Gpu3dFrame *frame, const GLuint base[2],
                           unsigned scale, GLuint screens[2]);

#endif
