/* The GPU's 3D with OpenGL ES 3.2. */
#include "drastic_gpu3d_gl.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GPU3D_SHADERS_GL
#include "gpu3d_shaders.h"

enum { TEXTURE_MEMORY, PALETTE_MEMORY, LAYERS_A, LAYERS_B, SCENE_COLOR, SCENE_ATTRIBUTES, SCENE_DEPTH, CAPTURED, PICTURE, SCREEN_TOP, SCREEN_BOTTOM, TEXTURES };

static struct {
  GLuint solid, blend, screen;
  GLuint constants, pass, vertices, indices, vertex_array, empty_array;
  GLuint textures[TEXTURES];
  GLuint scene_framebuffer, framebuffer;
  unsigned scale, bytes_per_pixel;
  Gpu3dCaptures captures;
  void *memory;
} g;

static GLuint compile(GLenum type, const char *source) {
  const GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &source, NULL);
  glCompileShader(shader);
  GLint compiled = GL_FALSE;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
  if (compiled) return shader;
  char log[1024] = "";
  glGetShaderInfoLog(shader, sizeof(log), NULL, log);
  printf("GPU 3D shader: %s\n", log);
  glDeleteShader(shader);
  return 0;
}

static GLuint link(const char *vertex_source, const char *fragment_source) {
  const GLuint vertex = compile(GL_VERTEX_SHADER, vertex_source);
  const GLuint fragment = compile(GL_FRAGMENT_SHADER, fragment_source);
  GLuint program = 0;
  if (vertex && fragment) {
    program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) { glDeleteProgram(program); program = 0; }
  }
  glDeleteShader(vertex);
  glDeleteShader(fragment);
  return program;
}

static void create_texture(unsigned index, GLenum target, GLenum format, unsigned width, unsigned height) {
  glDeleteTextures(1, &g.textures[index]);
  glGenTextures(1, &g.textures[index]);
  glBindTexture(target, g.textures[index]);
  if (target == GL_TEXTURE_2D_ARRAY) glTexStorage3D(target, 1, format, (GLsizei)width, (GLsizei)height, GPU3D_CAPTURES);
  else glTexStorage2D(target, 1, format, (GLsizei)width, (GLsizei)height);
  glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

bool drastic_gpu3d_gl_init(void) {
  memset(&g, 0, sizeof(g));
  g.solid = link(gpu3d_gl_polygon_vertex, gpu3d_gl_solid_fragment);
  g.blend = link(gpu3d_gl_polygon_vertex, gpu3d_gl_blend_fragment);
  g.screen = link(gpu3d_gl_screen_vertex, gpu3d_gl_screen_fragment);
  g.memory = calloc(1, drastic_gpu3d_memory_bytes());
  if (!g.solid || !g.blend || !g.screen || !g.memory) {
    drastic_gpu3d_gl_shutdown();
    return false;
  }
  glGenBuffers(1, &g.constants);
  glGenBuffers(1, &g.pass);
  glGenBuffers(1, &g.vertices);
  glGenBuffers(1, &g.indices);
  glGenVertexArrays(1, &g.vertex_array);
  glGenVertexArrays(1, &g.empty_array);
  glBindVertexArray(g.vertex_array);
  glBindBuffer(GL_ARRAY_BUFFER, g.vertices);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.indices);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Gpu3dVertex), (void *)offsetof(Gpu3dVertex, x));
  glVertexAttribIPointer(1, 1, GL_UNSIGNED_INT, sizeof(Gpu3dVertex), (void *)offsetof(Gpu3dVertex, color));
  glVertexAttribIPointer(2, 2, GL_SHORT, sizeof(Gpu3dVertex), (void *)offsetof(Gpu3dVertex, s));
  glVertexAttribIPointer(3, 1, GL_UNSIGNED_INT, sizeof(Gpu3dVertex), (void *)offsetof(Gpu3dVertex, texture));
  glVertexAttribIPointer(4, 1, GL_UNSIGNED_INT, sizeof(Gpu3dVertex), (void *)offsetof(Gpu3dVertex, attributes));
  for (unsigned i = 0; i < 5; i++) glEnableVertexAttribArray(i);
  glBindVertexArray(0);
  glGenFramebuffers(1, &g.scene_framebuffer);
  glGenFramebuffers(1, &g.framebuffer);
  create_texture(TEXTURE_MEMORY, GL_TEXTURE_2D, GL_R32UI, 512, 256);
  create_texture(PALETTE_MEMORY, GL_TEXTURE_2D, GL_R32UI, 512, 48);
  create_texture(PICTURE, GL_TEXTURE_2D, GL_R16UI, GPU3D_WIDTH, GPU3D_LINES);
  if (glGetError() != GL_NO_ERROR) {
    drastic_gpu3d_gl_shutdown();
    return false;
  }
  drastic_gpu3d_set_memory(g.memory);
  return true;
}

void drastic_gpu3d_gl_shutdown(void) {
  drastic_gpu3d_set_memory(NULL);
  glDeleteProgram(g.solid);
  glDeleteProgram(g.blend);
  glDeleteProgram(g.screen);
  glDeleteBuffers(1, &g.constants);
  glDeleteBuffers(1, &g.pass);
  glDeleteBuffers(1, &g.vertices);
  glDeleteBuffers(1, &g.indices);
  glDeleteVertexArrays(1, &g.vertex_array);
  glDeleteVertexArrays(1, &g.empty_array);
  glDeleteFramebuffers(1, &g.scene_framebuffer);
  glDeleteFramebuffers(1, &g.framebuffer);
  glDeleteTextures(TEXTURES, g.textures);
  free(g.memory);
  memset(&g, 0, sizeof(g));
}

static bool set_scale(unsigned scale) {
  if (g.scale == scale) return true;
  const unsigned width = GPU3D_WIDTH * scale, height = GPU3D_LINES * scale;
  create_texture(SCENE_COLOR, GL_TEXTURE_2D, GL_RGBA8, width, height);
  create_texture(SCENE_ATTRIBUTES, GL_TEXTURE_2D, GL_RGBA8, width, height);
  create_texture(SCENE_DEPTH, GL_TEXTURE_2D, GL_DEPTH32F_STENCIL8, width, height);
  create_texture(SCREEN_TOP, GL_TEXTURE_2D, GL_RGBA8, width, height);
  create_texture(SCREEN_BOTTOM, GL_TEXTURE_2D, GL_RGBA8, width, height);
  create_texture(CAPTURED, GL_TEXTURE_2D_ARRAY, GL_RGBA8, width, height);
  drastic_gpu3d_reset_captures(&g.captures);
  glBindFramebuffer(GL_FRAMEBUFFER, g.scene_framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.textures[SCENE_COLOR], 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, g.textures[SCENE_ATTRIBUTES], 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, g.textures[SCENE_DEPTH], 0);
  const GLenum outputs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
  glDrawBuffers(2, outputs);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
  g.scale = scale;
  return true;
}

static void bind(unsigned unit, GLenum target, GLuint texture) {
  glActiveTexture(GL_TEXTURE0 + unit);
  glBindTexture(target, texture);
}

static void upload(GLenum target, GLuint buffer, size_t bytes, const void *data) {
  glBindBuffer(target, buffer);
  glBufferData(target, (GLsizeiptr)bytes, data, GL_STREAM_DRAW);
}

static void upload_slots(unsigned index, const uint8_t *data, uint32_t used, unsigned rows) {
  glBindTexture(GL_TEXTURE_2D, g.textures[index]);
  for (unsigned slot = 0; used >> slot; slot++)
    if (used >> slot & 1u)
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, (GLint)(slot * rows), 512, (GLsizei)rows, GL_RED_INTEGER,
                      GL_UNSIGNED_INT, data + slot * rows * 2048);
}

static void set_draw_state(const Gpu3dDraw *draw) {
  const bool opaque = draw->kind == GPU3D_DRAW_OPAQUE;
  const bool color = draw->kind != GPU3D_DRAW_SHADOW_MASK && draw->kind != GPU3D_DRAW_SHADOW_SELF;
  glUseProgram(opaque ? g.solid : g.blend);
  glColorMask(color, color, color, color);
  if (opaque) glBlendFunci(1, GL_ONE, GL_ZERO);
  else glBlendFunci(1, GL_ZERO, GL_SRC_COLOR);
  if (opaque || draw->kind == GPU3D_DRAW_FIRST) glBlendFuncSeparatei(0, GL_ONE, GL_ZERO, GL_ONE, GL_ONE);
  else glBlendFuncSeparatei(0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE);
  glDepthMask(draw->depth_write);
  static const GLenum depth_tests[] = {GL_GREATER, GL_GEQUAL, GL_EQUAL};
  glDepthFunc(draw->kind == GPU3D_DRAW_SHADOW_SELF ? GL_ALWAYS : depth_tests[draw->depth_equal]);
  if (draw->depth_equal == 1) glEnable(GL_POLYGON_OFFSET_FILL);
  else glDisable(GL_POLYGON_OFFSET_FILL);
  glStencilMask(draw->stencil_write);
  switch (draw->kind) {
  case GPU3D_DRAW_OPAQUE:
    glStencilFunc(GL_ALWAYS, draw->stencil, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    break;
  case GPU3D_DRAW_SHADOW_MASK:
    glStencilFunc(GL_ALWAYS, draw->stencil, 0xff);
    glStencilOp(GL_KEEP, GL_REPLACE, GL_KEEP);
    break;
  case GPU3D_DRAW_SHADOW_SELF:
  case GPU3D_DRAW_SHADOW:
    glStencilFunc(GL_EQUAL, draw->stencil, draw->stencil_test);
    glStencilOp(GL_KEEP, GL_KEEP, GL_ZERO);
    break;
  default:
    glStencilFunc(GL_NOTEQUAL, draw->stencil, draw->stencil_test);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    break;
  }
}

static void draw_scene(const Gpu3dFrame *frame) {
  upload(GL_ARRAY_BUFFER, g.vertices, frame->vertex_count * sizeof(Gpu3dVertex), frame->vertices);
  glBindVertexArray(g.vertex_array);
  upload(GL_ELEMENT_ARRAY_BUFFER, g.indices, frame->index_count * sizeof(uint16_t), frame->indices);
  glActiveTexture(GL_TEXTURE0);
  upload_slots(TEXTURE_MEMORY, frame->textures, frame->texture_slots, 64);
  upload_slots(PALETTE_MEMORY, frame->palettes, frame->palette_slots, 8);

  glBindFramebuffer(GL_FRAMEBUFFER, g.scene_framebuffer);
  glViewport(0, 0, (GLsizei)(GPU3D_WIDTH * g.scale), (GLsizei)(GPU3D_LINES * g.scale));
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  glStencilMask(0xff);
  const GLfloat attributes[4] = {(float)frame->clear_id / 255.f, 0, frame->clear_fog ? 1.f : 0.f, 1};
  glClearBufferfv(GL_COLOR, 0, frame->clear_color);
  glClearBufferfv(GL_COLOR, 1, attributes);
  glClearBufferfi(GL_DEPTH_STENCIL, 0, frame->clear_depth, frame->clear_stencil);
  if (!frame->draw_count) return;

  bind(0, GL_TEXTURE_2D, g.textures[TEXTURE_MEMORY]);
  bind(1, GL_TEXTURE_2D, g.textures[PALETTE_MEMORY]);
  glEnable(GL_DEPTH_TEST);
  glEnable(GL_STENCIL_TEST);
  glEnable(GL_BLEND);
  glBlendEquationSeparatei(0, GL_FUNC_ADD, GL_MAX);
  glBlendEquationi(1, GL_FUNC_ADD);
  glPolygonOffset(0, 8);
  for (uint32_t i = 0; i < frame->draw_count; i++) {
    const Gpu3dDraw *draw = &frame->draws[i];
    if (draw->kind == GPU3D_DRAW_SHADOW_CLEAR) {
      const GLint zero = 0;
      glStencilMask(draw->stencil_write);
      glClearBufferiv(GL_STENCIL, 0, &zero);
      continue;
    }
    set_draw_state(draw);
    glDrawElements(draw->lines ? GL_LINES : GL_TRIANGLES, (GLsizei)draw->count, GL_UNSIGNED_SHORT,
                   (const void *)(uintptr_t)(draw->first * sizeof(uint16_t)));
  }
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_POLYGON_OFFSET_FILL);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  glStencilMask(0xff);
}

static void upload_layers(const Gpu3dFrame *frame, unsigned engine) {
  const bool small = frame->bytes_per_pixel == 2;
  if (g.bytes_per_pixel != frame->bytes_per_pixel) {
    create_texture(LAYERS_A, GL_TEXTURE_2D, small ? GL_RGB565 : GL_RGBA8, GPU3D_WIDTH, GPU3D_LINES * GPU3D_LAYERS);
    create_texture(LAYERS_B, GL_TEXTURE_2D, small ? GL_RGB565 : GL_RGBA8, GPU3D_WIDTH, GPU3D_LINES * GPU3D_LAYERS);
    g.bytes_per_pixel = frame->bytes_per_pixel;
  }
  glBindTexture(GL_TEXTURE_2D, g.textures[LAYERS_A + engine]);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, small ? GPU3D_WIDTH * 2 : 0);
  for (unsigned layer = 0; layer < GPU3D_LAYERS; layer++)
    if (frame->layer_mask[engine] >> layer & 1u)
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, (GLint)(layer * GPU3D_LINES), GPU3D_WIDTH, GPU3D_LINES,
                      small ? GL_RGB : GL_RGBA, small ? GL_UNSIGNED_SHORT_5_6_5 : GL_UNSIGNED_BYTE,
                      frame->layers[engine] + layer * GPU3D_LINES * GPU3D_WIDTH * 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
}

static void draw_picture(const Gpu3dPass *pass, GLuint base) {
  upload(GL_UNIFORM_BUFFER, g.pass, sizeof(*pass), pass);
  glBindBufferBase(GL_UNIFORM_BUFFER, 1, g.pass);
  bind(0, GL_TEXTURE_2D, g.textures[SCENE_COLOR]);
  bind(1, GL_TEXTURE_2D, g.textures[SCENE_ATTRIBUTES]);
  bind(2, GL_TEXTURE_2D, g.textures[SCENE_DEPTH]);
  bind(3, GL_TEXTURE_2D, base);
  bind(4, GL_TEXTURE_2D, g.textures[LAYERS_A + pass->engine]);
  bind(5, GL_TEXTURE_2D_ARRAY, g.textures[CAPTURED]);
  bind(6, GL_TEXTURE_2D, g.textures[PICTURE]);
  glViewport(0, 0, (GLsizei)(GPU3D_WIDTH * g.scale), (GLsizei)(GPU3D_LINES * g.scale));
  glUseProgram(g.screen);
  glBindVertexArray(g.empty_array);
  glDrawArrays(GL_TRIANGLES, 0, 3);
}

bool drastic_gpu3d_gl_draw(const Gpu3dFrame *frame, const GLuint base[2],
                           unsigned scale, GLuint screens[2]) {
  screens[0] = screens[1] = 0;
  glActiveTexture(GL_TEXTURE0);
  if (!set_scale(scale)) return false;
  Gpu3dPicture pictures[3];
  const unsigned count = drastic_gpu3d_plan(frame, scale, &g.captures, pictures);
  upload(GL_UNIFORM_BUFFER, g.constants, sizeof(*frame->constants), frame->constants);
  glBindBufferBase(GL_UNIFORM_BUFFER, 0, g.constants);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_BLEND);
  if (frame->scene) draw_scene(frame);
  glActiveTexture(GL_TEXTURE0);
  for (unsigned engine = 0; engine < 2; engine++)
    if (frame->layer_mask[engine]) upload_layers(frame, engine);
  if (frame->capture.from_picture) {
    glBindTexture(GL_TEXTURE_2D, g.textures[PICTURE]);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GPU3D_WIDTH, GPU3D_LINES, GL_RED_INTEGER, GL_UNSIGNED_SHORT, frame->picture);
  }
  for (unsigned i = 0; i < count; i++) {
    const Gpu3dPicture *picture = &pictures[i];
    glBindFramebuffer(GL_FRAMEBUFFER, g.framebuffer);
    if (picture->target < GPU3D_TARGET_CAPTURE) {
      screens[picture->target] = g.textures[SCREEN_TOP + picture->target];
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, screens[picture->target], 0);
    } else {
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, g.textures[CAPTURED], 0,
                                picture->target - GPU3D_TARGET_CAPTURE);
    }
    draw_picture(&picture->pass, base[picture->base]);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glBindVertexArray(0);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glActiveTexture(GL_TEXTURE0);
  return glGetError() == GL_NO_ERROR;
}
