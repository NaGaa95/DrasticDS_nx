#ifndef DRASTIC_NX_GPU3D_H
#define DRASTIC_NX_GPU3D_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "so_util.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 3D drawn by the GPU, at a multiple of the DS resolution.
 *
 * DraStic keeps running the game, its geometry engine and its 2D. While it
 * draws the lines of a frame, this module copies the polygons, and draws every
 * line that shows the 3D again with a few constant colours in its place. From
 * those pictures the GPU can put any 3D between the 2D layers, with their
 * windows, blending and translucent sprites. */

#define GPU3D_LINES 192u
#define GPU3D_WIDTH 256u
#define GPU3D_MAX_SCALE 8u

#define GPU3D_TEXTURE_BYTES 0x80000u /* four slots of 128 KiB */
#define GPU3D_PALETTE_BYTES 0x18000u /* six slots of 16 KiB */
#define GPU3D_MAX_VERTICES 20480u
#define GPU3D_MAX_INDICES 61440u
#define GPU3D_MAX_DRAWS 6144u

typedef struct {
  float x, y, z, w;    /* clip space, y pointing up; z/w is larger when nearer */
  uint32_t color;      /* 6 bits each of red, green and blue from bit 0, 8 and 16; alpha (0-31) from bit 24 */
  int16_t s, t;        /* sixteenths of a texel */
  uint32_t texture;    /* TEXIMAGE_PARAM */
  uint32_t attributes; /* palette base, from bit 16 the mode (2), 18 fog, 19 wireframe, 24 the polygon's ID (6) */
} Gpu3dVertex;

/* The stencil holds the polygon ID that was drawn last (bits 0-5), whether it
 * was translucent (6), and a shadow's mask, or in scenes without shadows
 * whether anything was drawn at all (7). */
typedef enum {
  GPU3D_DRAW_OPAQUE,        /* replaces the stencil */
  GPU3D_DRAW_FIRST,         /* where the stencil differs, which it replaces; doesn't blend */
  GPU3D_DRAW_TRANSLUCENT,   /* the same, but blends */
  GPU3D_DRAW_SHADOW_CLEAR,  /* the whole picture: clears the stencil */
  GPU3D_DRAW_SHADOW_MASK,   /* replaces the stencil where the depth test fails; no colour */
  GPU3D_DRAW_SHADOW_SELF,   /* clears the stencil where it is equal, at any depth; no colour */
  GPU3D_DRAW_SHADOW,        /* where the stencil is equal, which it clears; blends */
} Gpu3dDrawKind;

typedef struct {
  uint32_t first, count; /* indices */
  uint8_t kind;
  uint8_t stencil, stencil_test, stencil_write; /* the value, and the masks */
  uint8_t depth_write;
  uint8_t depth_equal;   /* 1 also draws at the same depth, 2 only there */
  uint8_t lines;         /* a wireframe: pairs of indices */
  uint8_t unused;
} Gpu3dDraw;

/* How a line of a screen is put together. */
enum {
  GPU3D_LINE_LAYERS = 1u << 0,      /* else the line is the base picture's */
  GPU3D_LINE_KEY = 1u << 1,         /* grey is only a mask: odd green where the layer shows */
  GPU3D_LINE_NO_BLEND = 1u << 2,    /* translucent pixels aren't blended with what is behind */
  GPU3D_LINE_TEST_BLEND = 1u << 3,  /* ... where the half picture isn't black */
  GPU3D_LINE_CAPTURE = 1u << 4,     /* the layer is a captured picture instead of the 3D (and grey is 32) */
  GPU3D_LINE_BANK_SHIFT = 5,        /* its video memory bank (2 bits) */
  GPU3D_LINE_BRIGHT_SHIFT = 8,      /* MASTER_BRIGHT: the factor (5 bits), from bit 13 down or up */
  GPU3D_LINE_DOWN = 1u << 13,
  GPU3D_LINE_PLAIN = 1u << 14,      /* the captured picture alone */
};

/* The constants every shader gets: std140, 16-byte rows. */
typedef struct {
  float size[4];          /* the picture's width and height, and their reciprocals */
  float depth[4];         /* nearest w (W-buffer, else 0), fog offset, fog range, scale */
  uint32_t flags[4];      /* DISP3DCNT, alpha reference */
  uint32_t fog_color[4];  /* red, green, blue (0-63), alpha (0-31) */
  uint32_t toon[32][4];   /* red, green, blue (0-63) */
  uint32_t edge[8][4];
  uint32_t fog[8][4];     /* 32 densities (0-127) */
  uint32_t lines[3][GPU3D_LINES / 4][4]; /* engine A's screen, engine B's, and engine A's picture for a capture */
  int32_t scroll[GPU3D_LINES / 4][4];    /* horizontal, of the 3D layer */
} Gpu3dConstants;

enum { GPU3D_LAYER_BASE, GPU3D_LAYER_BLACK, GPU3D_LAYER_GREY, GPU3D_LAYER_HALF, GPU3D_LAYERS };

typedef struct {
  /* In the renderer's memory. */
  Gpu3dConstants *constants;
  Gpu3dVertex *vertices;
  uint16_t *indices;
  uint8_t *textures, *palettes;
  uint8_t *layers[2]; /* per engine: GPU3D_LAYERS pictures of 256x192, 4 bytes a pixel, one below the other */
  uint8_t *picture;   /* 256x192, 2 bytes a pixel */

  uint32_t serial; /* every frame has another one */
  Gpu3dDraw draws[GPU3D_MAX_DRAWS];
  uint32_t vertex_count, index_count, draw_count;
  uint32_t texture_slots, palette_slots; /* the ones that are used */
  bool scene;                 /* this frame shows or captures the 3D */
  float clear_color[4];
  float clear_depth;
  uint8_t clear_id, clear_stencil;
  bool clear_fog;
  bool layered[2];            /* per engine: any line with GPU3D_LINE_LAYERS */
  uint8_t layer_mask[2];      /* the layers that are used */
  bool base_in_layers;        /* engine A's base is in layers[0], else in the core's own picture */
  uint8_t screen[2];          /* where the engine is shown: 0 top, 1 bottom */
  uint8_t bytes_per_pixel;    /* of the core's pictures and of the layers: 2 or 4 */
  /* What the game copies into a bank of video memory, and shows from there in
   * a later frame: engine A's picture or the 3D alone, perhaps blended with a
   * bank's. Every copy has a number, whose bit 0 is screen[0]. */
  struct {
    uint32_t number; /* 0: none */
    bool three_d, blend;
    bool from_picture; /* the other bank is in picture, else it was captured */
    uint8_t bank, other, eva, evb;
  } capture;
  uint32_t shows_capture[2][4]; /* per engine and bank: the number of the copy that is shown, or 0 */
  uint32_t blends_capture;      /* the same for capture.other */
} Gpu3dFrame;

/* The constants of one picture: std140. */
typedef struct {
  uint32_t engine, output; /* 0 a screen, 1 a capture of engine A's picture, 2 of the 3D alone */
  uint32_t base_in_layers;
  uint32_t blend;          /* a capture's, see screen.frag */
  uint8_t captured[4];     /* where each bank's captured picture is */
  uint32_t unused[3];
} Gpu3dPass;

/* The captured pictures a renderer keeps: the four banks', and one to draw the
 * next capture to. */
enum { GPU3D_CAPTURES = 5, GPU3D_TARGET_CAPTURE = 2 };
typedef struct {
  uint8_t picture[4];
  uint32_t number[4];
} Gpu3dCaptures;

typedef struct {
  Gpu3dPass pass;
  uint8_t target; /* 0 the top screen, 1 the bottom one, from GPU3D_TARGET_CAPTURE a captured picture */
  uint8_t base;   /* the core's picture that belongs to it: 0 or 1 */
} Gpu3dPicture;

/* Before so_finalize. */
bool drastic_gpu3d_install(so_module *module);
/* What the two frames need of the renderer's memory, half of it each. The GPU
 * may read it until the core's picture with the same index is drawn again.
 * Without memory, DraStic draws the 3D. */
size_t drastic_gpu3d_memory_bytes(void);
void drastic_gpu3d_set_memory(uint8_t *memory);
/* 0 or 1: DraStic draws the 3D. From the presentation thread. */
void drastic_gpu3d_set_scale(unsigned scale);
unsigned drastic_gpu3d_scale(void);
/* The frame that belongs to a completed picture, or NULL if it has no 3D. */
const Gpu3dFrame *drastic_gpu3d_completed(unsigned bank);
void drastic_gpu3d_reset_captures(Gpu3dCaptures *captures);
/* After the scene itself, the pictures to draw for a frame, in this order. */
unsigned drastic_gpu3d_plan(const Gpu3dFrame *frame, unsigned scale, Gpu3dCaptures *captures,
                            Gpu3dPicture pictures[3]);
/* Whether the core's own pictures have the 3D. Savestates keep one, so this is
 * asked before one is made. If it is false, it will be true in a few frames,
 * and stays so for a few. */
bool drastic_gpu3d_picture_complete(void);
/* On the emulation thread, when the core completes a picture. */
void drastic_gpu3d_flip(unsigned completed);

#ifdef __cplusplus
}
#endif

#endif
