/* Reads the 3D scene and the 2D layers out of DraStic for the GPU. */
#include "drastic_gpu3d.h"

#include <sched.h>
#include <string.h>

#include "core_patch.h"
#ifdef __SWITCH2__
#include "nx2/core_memory.h"
#else
static void core_video_memory_changed(const void *start, size_t size) { (void)start; (void)size; }
#endif

/* r2.6.0.4a build 109. The emulated machine: */
enum {
  MACHINE_BUS = 0x35d9930,
  MACHINE_GPU = 0x36d6ec0,
  MACHINE_CONFIG = 0x8a658,
  CONFIG_NO_EDGE_MARKING = 0x49c,
  CONFIG_THREADED_3D = 0x468,

  GPU_BANKS = 0x10,             /* 9 of {kind, control, first slot of 16 KiB, size} */
  GPU_SLOT_BASE = 0xa0,         /* pointers; to each the offset in video memory is added */
  GPU_BANK_DATA = 0x20a0,
  GPU_ENGINE = 0x2e78,
  GPU_ENGINE_BYTES = 0x81420,
  GPU_TEXTURE = 0x2180,         /* 4 pointers to slots of 128 KiB */
  GPU_TEXTURE_PALETTE = 0x21a0, /* 6 pointers to slots of 16 KiB */
  GPU_PUBLISH = 0x1056c0,       /* what the publishing function gets */
  GPU_3D_PENDING = 0x34ec78,    /* threaded 3D job queued, not yet started */
  GPU_3D = 0x356cb0,

  ENGINE_VRAM_WINDOW = 0x08, /* all of it as the engines see it */
  ENGINE_FRAMEBUFFER = 0x38,
  ENGINE_DISPCNT = 0x90,
  ENGINE_BLDCNT = 0xa0,
  ENGINE_MASTER_BRIGHT = 0xa6,
  ENGINE_WINDOW_FLAGS = 0xb4,
  ENGINE_INDEX = 0xb7,
  ENGINE_NO_FRAMEBUFFER = 0xb8,
  ENGINE_NO_BLENDING = 0xb9,     /* with the same line of an earlier picture, which is an option */
  ENGINE_BG = 0xc0,
  ENGINE_SPRITE = 0x380,
  ENGINE_SPRITE_LIST = 0x2f80,   /* [priority][line][128] */
  ENGINE_SPRITE_COUNT = 0x20f80, /* [priority][line] */
  ENGINE_LINE_MODE = 0x21340,    /* 1: translucent sprites, 2: sprites that are bitmaps */
  ENGINE_SPRITE_SCREEN = 0x21400, /* twelve of those that cover the screen */
  SPRITE_BYTES = 88,
  SPRITE_DATA = 56,
  SPRITE_STRIDE = 68,
  SPRITE_X = 70,
  SPRITE_Y = 72,
  SPRITE_KIND = 82,
  BG_BYTES = 0xb0,
  BG_SPAN_X = 0x58, /* clip-span accumulator for a non-wrapping affine layer */
  BG_SPAN_Y = 0x70,
  BG_CURRENT = 0x90, /* x and y of an affine layer, which every line advances */
  BG_CONTROL = 0x98,
  BG_HOFS = 0x9a,
  BG_AFFINE = 0x9e, /* PA, PC, PB, PD */
  BG_AFFINE_DIRTY = 0xae,

  /* In what the line function gets for engine A. The modes are 0 without a source. */
  CAPTURE_READ_OFFSET = 0x48,
  CAPTURE_WIDTH = 0x4c,
  CAPTURE_BANK = 0x4e,
  CAPTURE_OTHER_BANK = 0x4f,
  CAPTURE_HEIGHT = 0x50,
  CAPTURE_SOURCE_A = 0x51, /* 1 the picture, 2 the 3D */
  CAPTURE_SOURCE_B = 0x52, /* 3 video memory */
  CAPTURE_BLEND = 0x53,
  CAPTURE_EVA = 0x54,
  CAPTURE_EVB = 0x55,
  BUS_DISPCAPCNT = 0x1b0d4,

  G3_EMITTED = 0x64c,
  G3_SCREEN_X = 0x17f0,
  G3_SCREEN_Y = 0x3070,
  G3_SCREEN_Z = 0x48f0,
  G3_SCREEN_W = 0x6170,
  G3_EDGE_COLOR = 0x9924,
  G3_TOON_TABLE = 0x9934,
  G3_FOG_TABLE = 0x9974,
  G3_DISP3DCNT = 0x9a88,
  G3_CLEAR_COLOR = 0x9a8c,
  G3_FOG_COLOR = 0x9a9c,
  G3_CLEAR_DEPTH = 0x9aa6,
  G3_FOG_OFFSET = 0x9aaa,
  G3_VIEWPORT_SIZE = 0x9ab6,
  G3_VIEWPORT_ORIGIN = 0x9aba,
  G3_ALPHA_REFERENCE = 0x9abf,
  G3_BANK = 0x9ac0,
  G3_SWAP_PARAMETERS = 0x9acc, /* of the scene that is shown */
  G3_VERTEX_BANK = 0x9ad4,
  G3_VERTEX_BANK_BYTES = 0x18004,
  G3_OPAQUE = 0x39ae0,
  G3_TRANSLUCENT = 0x59af0,
  G3_POLYGON_BANK_BYTES = 0x10008,
  G3_POLYGON_COUNT = 0x10000,
  BANK_VERTICES = 6144,
  BANK_POLYGONS = 2048,
};

/* The core's functions, and where they are called. */
enum {
  FRAME_OPEN = 0x3c938,
  FRAME_OPEN_CALL = 0x2cbfc,
  FLIP = 0x1cb14,
  FLIP_CALL = 0x3d2bc,
  RENDER_LINE = 0x4c610,
  RENDER_LINE_CALL = 0x500f8,
  LOOKUP_3D_LINE = 0x5f9f4,
  LOOKUP_3D_LINE_CALL = 0x495a4,
  ROUND_CORNERS = 0x908a4,
  ROUND_CORNERS_CALL = 0x681b4,
  DRAW_3D = 0x5f2b4,
  DRAW_3D_CALL = 0x2cc08,
  DRAW_3D_THREADED = 0x5f3fc,
  DRAW_3D_THREADED_CALL = 0x2c9c4,
  PUBLISH_3D = 0x5f4b4,
  DISPLAY_STATE = 0x3f2d1f8,
  DISPLAY_WRITE_BANK = 0x958,
  DISPLAY_COLOR_BITS = 0x95c,
  SCREEN_BYTES = 0xc0000,
};

enum { LAYER_STRIDE = GPU3D_WIDTH * 4, ROW_BYTES = GPU3D_WIDTH * 2, BANK_KIND_BACKGROUND = 6 };

typedef struct {
  uint32_t texture;
  uint32_t attributes;
  uint32_t vertex_count;
  uint32_t unused0;
  uint64_t unused1;
  uint16_t palette;
  uint16_t first_vertex;
  uint32_t unused2;
} CorePolygon;

typedef struct {
  int32_t w;
  uint16_t x, y, z, color;
  int16_t s, t;
} CoreVertex;

typedef struct { float x, y, z, w; } Corner;

/* 3D rendering registers latched when the core begins rasterizing (line 214),
 * before a game can overwrite them for the following frame during VBlank. */
typedef struct {
  uint32_t disp3dcnt, clear_color, fog_color;
  uint16_t clear_depth, fog_offset;
  uint8_t alpha_reference;
  uint16_t edge_color[8];
  uint16_t toon_table[32];
  uint8_t fog_table[32];
} SceneRegs;

static struct {
  uint8_t *display;
  void (*frame_open)(uint8_t *gpu);
  void (*flip)(void);
  void (*render_line)(uint8_t *engine, uint8_t *output, uint32_t line, uint8_t *capture);
  uint8_t *(*lookup_line)(const uint8_t *gpu, uint32_t line);
  void (*draw_3d)(uint8_t *gpu, uint32_t skip);
  int (*draw_3d_threaded)(uint8_t *gpu, uint32_t skip);
  int (*publish_3d)(uint8_t *at);
} g_core;

static Gpu3dFrame g_frames[2];
static bool g_has_memory;
static Gpu3dFrame *g_frame;  /* the one that is being drawn, or NULL */
static bool g_completed[2];
static unsigned g_scale;
static Corner g_corners[2][BANK_VERTICES];

/* The core's own 3D, at the DS resolution, is only drawn for what the game
 * captures, for what the GPU doesn't draw, and for the pictures in savestates. */
enum { KEEP_FRAMES = 60 };
static unsigned g_wanted_frames;   /* it is drawn for so many more frames */
static uint32_t g_drawn;           /* bit 0: the last picture was drawn, 1: the one before it */
static bool g_frame_complete;      /* the frame that is being drawn has the core's 3D */
static bool g_last_complete;       /* the last one had */
static bool g_picture_complete;    /* so had the one before it, which is the one that savestates get */
static unsigned g_waited;          /* pictures without it since it was asked for */
enum { LONGEST_WAIT = 30 };        /* (frame skipping can leave it out for good) */
static struct {
  uint32_t number;                          /* of the captured picture in this bank, or 0 */
  uint8_t rows[GPU3D_LINES * ROW_BYTES];    /* it, to notice when the game changes it */
} g_banks[4];
static uint32_t g_captures;                 /* so far */
static uint32_t g_serial;
static unsigned g_captured_lines;
static const uint32_t *g_flat_line;
static uint32_t g_flat[4][GPU3D_WIDTH];
static SceneRegs g_regs;
static bool g_has_regs;
static const uint8_t *g_write_bank;

static uint16_t read16(const void *at) { uint16_t v; memcpy(&v, at, 2); return v; }
static uint32_t read32(const void *at) { uint32_t v; memcpy(&v, at, 4); return v; }
static uint8_t *read_pointer(const void *at) { uint8_t *v; memcpy(&v, at, 8); return v; }

static unsigned write_bank(void) {
  return read32(g_core.display + DISPLAY_WRITE_BANK) & 1u;
}

/* 5 bits to 6, as the DS does it */
static uint32_t expand(uint32_t value) {
  value &= 31u;
  return value ? value * 2 + 1 : 0;
}

static uint32_t expand_color(uint32_t color) {
  return expand(color) | expand(color >> 5) << 8 | expand(color >> 10) << 16;
}

/* Turns the corners of a batch of polygons into whole pixels, like the core's
 * own function, and also keeps them as they are. */
static void round_corners(uint8_t *g3, const uint32_t *reciprocal, const uint32_t *shift) {
  const uint32_t count = read32(g3 + G3_EMITTED);
  int32_t *x = (int32_t *)(g3 + G3_SCREEN_X);
  int32_t *y = (int32_t *)(g3 + G3_SCREEN_Y);
  int32_t *z = (int32_t *)(g3 + G3_SCREEN_Z);
  const int32_t *w = (const int32_t *)(g3 + G3_SCREEN_W);
  const uint32_t width = read16(g3 + G3_VIEWPORT_SIZE);
  const uint32_t height = read16(g3 + G3_VIEWPORT_SIZE + 2);
  const uint32_t left = read16(g3 + G3_VIEWPORT_ORIGIN);
  const uint32_t top = GPU3D_LINES - (height + read16(g3 + G3_VIEWPORT_ORIGIN + 2));
  const unsigned bank = g3[G3_BANK] & 1u;
  const uint32_t stored = read32(g3 + G3_VERTEX_BANK + bank * G3_VERTEX_BANK_BYTES +
                                 BANK_VERTICES * sizeof(CoreVertex));
  Corner *corner = stored >= count && stored <= BANK_VERTICES
                       ? &g_corners[bank][stored - count] : NULL;

  for (uint32_t i = 0; i < count; i++) {
    const int64_t distance = w[i];
    const int64_t right = distance + x[i], down = distance - y[i], far = distance + z[i];
    if (corner) {
      const float scale = distance ? 0.5f / (float)distance : 0;
      corner[i].x = (float)right * scale * (float)width + (float)left;
      corner[i].y = (float)down * scale * (float)height + (float)(int32_t)top;
      corner[i].z = (float)far * scale;
      corner[i].w = (float)distance;
    }
    const uint64_t factor = reciprocal[i];
    uint64_t depth = (uint64_t)far * factor;
    depth -= (depth + 0x7fff) >> 15;
    x[i] = (int32_t)((uint32_t)((uint64_t)right * width * factor >> ((63 - shift[i]) & 63)) + left);
    y[i] = (int32_t)((uint32_t)((uint64_t)down * height * factor >> ((63 - shift[i]) & 63)) + top);
    z[i] = (int32_t)(uint32_t)(depth >> ((48 - shift[i]) & 63));
  }
}

typedef struct {
  Gpu3dFrame *frame;
  const CoreVertex *vertices;
  const Corner *corners;
  float nearest; /* W-buffer: the smallest w; 0 for the Z-buffer */
  bool shadows;
  bool empty;    /* the rear plane is transparent */
} SceneBuilder;

static unsigned polygon_corners(const CorePolygon *polygon) { return polygon->vertex_count & 15u; }
static unsigned polygon_alpha(const CorePolygon *polygon) { return polygon->attributes >> 16 & 31u; }
static unsigned polygon_id(const CorePolygon *polygon) { return polygon->attributes >> 24 & 63u; }
static unsigned polygon_mode(const CorePolygon *polygon) { return polygon->attributes >> 4 & 3u; }
static unsigned texture_format(const CorePolygon *polygon) { return polygon->texture >> 26 & 7u; }

static bool polygon_valid(const CorePolygon *polygon) {
  const unsigned count = polygon_corners(polygon);
  return count >= 3 && polygon->first_vertex + count <= BANK_VERTICES;
}

static void use_texture(Gpu3dFrame *frame, const CorePolygon *polygon) {
  static const uint8_t bits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
  const unsigned format = texture_format(polygon);
  if (!format) return;
  const uint32_t at = (polygon->texture & 0xffffu) * 8;
  const uint32_t bytes = (8u << (polygon->texture >> 20 & 7)) * (8u << (polygon->texture >> 23 & 7)) * bits[format] / 8;
  const uint32_t end = at + bytes - 1;
  for (uint32_t slot = at >> 17; slot <= end >> 17 && slot < 4; slot++)
    frame->texture_slots |= 1u << slot;
  if (format == 5) frame->texture_slots |= 2u;
  if (format == 7) return;
  const uint32_t palette = (polygon->palette & 0x1fffu) * (format == 2 ? 8 : 16);
  const uint32_t length = format == 5 ? 0x10000 : 512;
  for (uint32_t slot = palette >> 14; slot <= (palette + length - 1) >> 14 && slot < 6; slot++)
    frame->palette_slots |= 1u << slot;
}

/* Games show 2D pictures as rectangles in the 3D, one texel a pixel. The DS
 * puts them on whole pixels and takes the texel at a pixel's upper left corner,
 * and games allow for that with odd coordinates. Gives such a rectangle the
 * coordinates that show the same texels at any resolution. */
static bool align_picture(const SceneBuilder *scene, const CorePolygon *polygon, Gpu3dVertex *vertices,
                          const uint16_t pixels[4][2]) {
  const CoreVertex *corner = &scene->vertices[polygon->first_vertex];
  if (polygon_corners(polygon) != 4 || !texture_format(polygon)) return false;
  for (unsigned i = 1; i < 4; i++)
    if (corner[i].w != corner[0].w || corner[i].z != corner[0].z) return false;
  for (unsigned axis = 0; axis < 2; axis++) {
    /* Two corners have one coordinate, two the other, and their texels agree. */
    unsigned low = 0, high = 0;
    for (unsigned i = 1; i < 4; i++) {
      if (pixels[i][axis] < pixels[low][axis]) low = i;
      if (pixels[i][axis] > pixels[high][axis]) high = i;
    }
    const int length = pixels[high][axis] - pixels[low][axis];
    const int from = axis ? vertices[low].t : vertices[low].s, to = axis ? vertices[high].t : vertices[high].s;
    const int texels = to - from, error = (texels < 0 ? -texels : texels) - length * 16;
    if (length <= 0 || error > 16 + length / 4 || error < -16 - length / 4) return false;
    unsigned lows = 0;
    for (unsigned i = 0; i < 4; i++) {
      const bool is_low = pixels[i][axis] == pixels[low][axis];
      const int texel = axis ? vertices[i].t : vertices[i].s;
      if ((!is_low && pixels[i][axis] != pixels[high][axis]) || texel != (is_low ? from : to)) return false;
      lows += is_low;
    }
    if (lows != 2) return false;
  }
  for (unsigned axis = 0; axis < 2; axis++) {
    unsigned low = 0, high = 0;
    for (unsigned i = 1; i < 4; i++) {
      if (pixels[i][axis] < pixels[low][axis]) low = i;
      if (pixels[i][axis] > pixels[high][axis]) high = i;
    }
    const int length = pixels[high][axis] - pixels[low][axis];
    const int from = axis ? vertices[low].t : vertices[low].s, to = axis ? vertices[high].t : vertices[high].s;
    const int first = to < from ? (from & ~15) + 16 : from & ~15;
    const int last = to < from ? first - length * 16 : first + length * 16;
    for (unsigned i = 0; i < 4; i++) {
      const int texel = pixels[i][axis] == pixels[low][axis] ? first : last;
      if (axis) vertices[i].t = (int16_t)texel;
      else vertices[i].s = (int16_t)texel;
    }
  }
  return true;
}

/* Adds a polygon's vertices and indices. */
static void add_polygon(SceneBuilder *scene, const CorePolygon *polygon, bool lines) {
  static const uint8_t strip[4] = {0, 1, 3, 2};
  Gpu3dFrame *frame = scene->frame;
  const unsigned count = polygon_corners(polygon);
  const bool in_strip = count == 4 && (polygon->vertex_count & 0x40u);
  const uint32_t first = frame->vertex_count;
  if (first + count > GPU3D_MAX_VERTICES || frame->index_count + count * 3 > GPU3D_MAX_INDICES) return;

  const unsigned alpha = polygon_alpha(polygon);
  const uint32_t attributes = (polygon->palette & 0x1fffu) | polygon_mode(polygon) << 16 |
                              (polygon->attributes >> 15 & 1u) << 18 | (alpha == 0) << 19 |
                              polygon_id(polygon) << 24;
  uint16_t pixels[4][2];
  for (unsigned i = 0; i < count; i++) {
    const unsigned at = polygon->first_vertex + (in_strip ? strip[i] : i);
    const CoreVertex *from = &scene->vertices[at];
    const Corner *corner = &scene->corners[at];
    Gpu3dVertex *to = &frame->vertices[first + i];
    const float w = corner->w > 0 ? corner->w : 1.f;
    to->x = (corner->x * (2.f / GPU3D_WIDTH) - 1.f) * w;
    to->y = (1.f - corner->y * (2.f / GPU3D_LINES)) * w;
    /* (the farthest corner is still nearer than the rear plane) */
    to->z = scene->nearest > 0 ? scene->nearest : (1.f - corner->z * (0xfffe00 / 16777216.f)) * w;
    to->w = w;
    to->color = expand_color(from->color) | (alpha ? alpha : 31u) << 24;
    to->s = from->s;
    to->t = from->t;
    to->texture = polygon->texture;
    to->attributes = attributes;
    if (i < 4) { pixels[i][0] = from->x; pixels[i][1] = from->y; }
  }
  if (align_picture(scene, polygon, &frame->vertices[first], pixels)) {
    for (unsigned i = 0; i < 4; i++) {
      Gpu3dVertex *to = &frame->vertices[first + i];
      to->x = ((float)pixels[i][0] * (2.f / GPU3D_WIDTH) - 1.f) * to->w;
      to->y = (1.f - (float)pixels[i][1] * (2.f / GPU3D_LINES)) * to->w;
    }
  }
  frame->vertex_count += count;

  uint16_t *index = frame->indices + frame->index_count;
  if (lines) {
    for (unsigned i = 0; i < count; i++) {
      *index++ = (uint16_t)(first + i);
      *index++ = (uint16_t)(first + (i + 1) % count);
    }
    frame->index_count += count * 2;
  } else {
    for (unsigned i = 1; i + 1 < count; i++) {
      *index++ = (uint16_t)first;
      *index++ = (uint16_t)(first + i);
      *index++ = (uint16_t)(first + i + 1);
    }
    frame->index_count += (count - 2) * 3;
  }
  use_texture(frame, polygon);
}

static void add_draw(Gpu3dFrame *frame, Gpu3dDraw draw) {
  if (draw.kind != GPU3D_DRAW_SHADOW_CLEAR && !draw.count) return;
  if (frame->draw_count < GPU3D_MAX_DRAWS) frame->draws[frame->draw_count++] = draw;
}

/* The DS draws these where the depth is about the same. That is exact between
 * polygons that face the screen (2D pictures in the 3D). Others lie on the
 * polygons they are drawn with, so it is enough to let them win there. */
static uint8_t depth_equal(const SceneBuilder *scene, const CorePolygon *polygon) {
  if (!(polygon->attributes >> 14 & 1u)) return 0;
  const CoreVertex *corner = &scene->vertices[polygon->first_vertex];
  for (unsigned i = 1; i < polygon_corners(polygon); i++)
    if (corner[i].z != corner[0].z || corner[i].w != corner[0].w) return 1;
  return 2;
}
static bool wireframe(const CorePolygon *polygon) { return polygon_alpha(polygon) == 0; }

/* Sorts valid polygons by lowest line, then highest, then submission order,
 * matching the DS and DraStic's two-pass bucket sort. */
static uint32_t sort_by_y(const SceneBuilder *scene, const CorePolygon *polygons, uint32_t count,
                          uint16_t order[BANK_POLYGONS]) {
  static uint8_t top[BANK_POLYGONS], bottom[BANK_POLYGONS];
  static uint16_t temp[BANK_POLYGONS];
  uint16_t bucket[GPU3D_LINES + 1], start[GPU3D_LINES + 1];
  memset(bucket, 0, sizeof(bucket));
  uint32_t used = 0;
  for (uint32_t i = 0; i < count; i++) {
    if (!polygon_valid(&polygons[i])) continue;
    unsigned lo = GPU3D_LINES, hi = 0;
    const unsigned n = polygon_corners(&polygons[i]);
    for (unsigned j = 0; j < n; j++) {
      unsigned y = scene->vertices[polygons[i].first_vertex + j].y;
      if (y > GPU3D_LINES) y = GPU3D_LINES;
      if (y < lo) lo = y;
      if (y > hi) hi = y;
    }
    top[i] = (uint8_t)lo;
    bottom[i] = (uint8_t)hi;
    bucket[lo]++;
    used++;
  }
  if (!used) return 0;
  for (unsigned y = 0, sum = 0; y <= GPU3D_LINES; y++) { start[y] = (uint16_t)sum; sum += bucket[y]; }
  memset(bucket, 0, sizeof(bucket));
  for (uint32_t i = 0; i < count; i++) {
    if (!polygon_valid(&polygons[i])) continue;
    temp[start[top[i]]++] = (uint16_t)i;
    bucket[bottom[i]]++;
  }
  for (unsigned y = 0, sum = 0; y <= GPU3D_LINES; y++) { start[y] = (uint16_t)sum; sum += bucket[y]; }
  for (uint32_t k = 0; k < used; k++) {
    const uint16_t i = temp[k];
    order[start[bottom[i]]++] = i;
  }
  return used;
}

static uint16_t g_polygon_order[BANK_POLYGONS];

/* The order of polygons that don't blend only matters between those that are
 * drawn at the same depth, so they are grouped by what they need after the
 * DS's Y-sort. */
static void add_opaque(SceneBuilder *scene, const CorePolygon *polygons, uint32_t count) {
  Gpu3dFrame *frame = scene->frame;
  const bool shadows = scene->shadows; /* only they look at the ID */
  const uint32_t used = sort_by_y(scene, polygons, count, g_polygon_order);
  if (!used) return;
  for (unsigned group = 0; group < 6; group++) {
    const bool lines = group & 1u;
    const unsigned equal = group / 2;
    uint64_t ids = 0;
    for (uint32_t k = 0; k < used; k++) {
      const CorePolygon *polygon = &polygons[g_polygon_order[k]];
      if (depth_equal(scene, polygon) == equal && wireframe(polygon) == lines)
        ids |= UINT64_C(1) << (shadows ? polygon_id(polygon) : 0);
    }
    while (ids) {
      const unsigned id = (unsigned)__builtin_ctzll(ids);
      ids &= ids - 1;
      Gpu3dDraw draw = {.first = frame->index_count, .kind = GPU3D_DRAW_OPAQUE,
                        .stencil = (uint8_t)(shadows ? id : 0x80), .stencil_write = shadows ? 0x7f : 0xff,
                        .depth_write = 1, .depth_equal = (uint8_t)equal, .lines = lines};
      for (uint32_t k = 0; k < used; k++) {
        const CorePolygon *polygon = &polygons[g_polygon_order[k]];
        if (depth_equal(scene, polygon) == equal && wireframe(polygon) == lines &&
            (!shadows || polygon_id(polygon) == id))
          add_polygon(scene, polygon, lines);
      }
      draw.count = frame->index_count - draw.first;
      add_draw(frame, draw);
    }
  }
}

/* Has pixels that don't blend: a texture with its own alpha on a solid polygon */
static bool partly_opaque(const CorePolygon *polygon) {
  const unsigned format = texture_format(polygon);
  return polygon_alpha(polygon) == 31 && (format == 1 || format == 6);
}

static bool same_state(const CorePolygon *a, const CorePolygon *b) {
  return ((a->attributes ^ b->attributes) & 0x3f004830u) == 0 && partly_opaque(a) == partly_opaque(b);
}

static void add_translucent(SceneBuilder *scene, const CorePolygon *polygons, uint32_t count, bool manual) {
  Gpu3dFrame *frame = scene->frame;
  uint16_t *order = g_polygon_order;
  uint32_t used = 0;
  if (manual) {
    for (uint32_t i = 0; i < count; i++)
      if (polygon_valid(&polygons[i])) order[used++] = (uint16_t)i;
  } else {
    used = sort_by_y(scene, polygons, count, order);
  }

  bool mask_open = false;
  for (uint32_t from = 0, to; from < used; from = to) {
    const CorePolygon *polygon = &polygons[order[from]];
    const uint8_t id = (uint8_t)polygon_id(polygon);
    Gpu3dDraw draw = {.first = frame->index_count,
                      .depth_write = polygon->attributes >> 11 & 1u, .depth_equal = depth_equal(scene, polygon)};
    for (to = from; to < used && same_state(polygon, &polygons[order[to]]) &&
                    depth_equal(scene, &polygons[order[to]]) == draw.depth_equal; to++)
      add_polygon(scene, &polygons[order[to]], false);
    draw.count = frame->index_count - draw.first;

    if (polygon_mode(polygon) == 3) {
      draw.stencil_write = 0x80;
      if (!id) {
        if (!mask_open) add_draw(frame, (Gpu3dDraw){.kind = GPU3D_DRAW_SHADOW_CLEAR, .stencil_write = 0x80});
        mask_open = true;
        draw.kind = GPU3D_DRAW_SHADOW_MASK;
        draw.stencil = 0x80;
        draw.depth_write = 0;
        add_draw(frame, draw);
      } else {
        mask_open = false;
        Gpu3dDraw self = draw;
        self.kind = GPU3D_DRAW_SHADOW_SELF;
        self.stencil = id;
        self.stencil_test = 0x3f;
        self.depth_write = 0;
        add_draw(frame, self);
        draw.kind = GPU3D_DRAW_SHADOW;
        draw.stencil = draw.stencil_test = 0x80;
        add_draw(frame, draw);
      }
      continue;
    }
    if (partly_opaque(polygon)) {
      Gpu3dDraw solid = draw;
      solid.kind = GPU3D_DRAW_OPAQUE;
      solid.stencil = scene->shadows ? id : 0x80;
      solid.stencil_write = scene->shadows ? 0x7f : 0xff;
      solid.depth_write = 1;
      add_draw(frame, solid);
    }
    draw.stencil = (scene->shadows ? 0x40 : 0xc0) | id;
    draw.stencil_write = scene->shadows ? 0x7f : 0xff;
    if (scene->empty && !scene->shadows) {
      /* On nothing, the first polygon's colour stays as it is. */
      Gpu3dDraw first = draw;
      first.kind = GPU3D_DRAW_FIRST;
      first.stencil_test = 0x80;
      add_draw(frame, first);
    }
    draw.kind = GPU3D_DRAW_TRANSLUCENT;
    draw.stencil_test = draw.stencil_write;
    add_draw(frame, draw);
  }
}

static void read_scene_regs(const uint8_t *g3, SceneRegs *regs) {
  regs->disp3dcnt = read32(g3 + G3_DISP3DCNT);
  regs->clear_color = read32(g3 + G3_CLEAR_COLOR);
  regs->fog_color = read32(g3 + G3_FOG_COLOR);
  regs->clear_depth = read16(g3 + G3_CLEAR_DEPTH);
  regs->fog_offset = read16(g3 + G3_FOG_OFFSET);
  regs->alpha_reference = g3[G3_ALPHA_REFERENCE];
  memcpy(regs->edge_color, g3 + G3_EDGE_COLOR, sizeof(regs->edge_color));
  memcpy(regs->toon_table, g3 + G3_TOON_TABLE, sizeof(regs->toon_table));
  memcpy(regs->fog_table, g3 + G3_FOG_TABLE, sizeof(regs->fog_table));
}

static void set_constants(Gpu3dFrame *frame, const uint8_t *g3, const SceneRegs *regs, const SceneBuilder *scene) {
  Gpu3dConstants *constants = frame->constants;
  const uint8_t *config = g3 - GPU_3D - MACHINE_GPU + MACHINE_CONFIG;
  const uint32_t control = regs->disp3dcnt & ~(read32(config + CONFIG_NO_EDGE_MARKING) ? 0x20u : 0);
  const uint32_t clear = regs->clear_color;
  const uint32_t fog_color = regs->fog_color;
  const uint32_t clear_depth = regs->clear_depth & 0x7fffu;
  const uint32_t fog_step = 0x400u >> (control >> 8 & 15u);
  constants->depth[0] = scene->nearest;
  constants->depth[1] = (float)(regs->fog_offset & 0x7fffu);
  constants->depth[2] = (float)(fog_step ? fog_step : 1u);
  constants->depth[3] = 1.f;
  const float depth = clear_depth == 0x7fff ? 0xffffff : (float)(clear_depth << 9);
  frame->clear_depth = scene->nearest > 0 ? scene->nearest / (depth > 1 ? depth : 1) : 1.f - depth / 0x1000000;
  const float alpha = (float)(clear >> 16 & 31u) / 31.f;
  for (unsigned i = 0; i < 3; i++) frame->clear_color[i] = (float)expand(clear >> (i * 5)) / 63.f;
  frame->clear_color[3] = alpha;
  frame->clear_id = clear >> 24 & 63u;
  frame->clear_fog = clear >> 15 & 1u;
  frame->clear_stencil = frame->clear_id | (scene->shadows || scene->empty ? 0 : 0x80);
  constants->flags[0] = control;
  constants->flags[1] = control & 4u ? regs->alpha_reference : 0;
  /* (which the core keeps as 6 bits a byte) */
  for (unsigned i = 0; i < 4; i++) constants->fog_color[i] = fog_color >> (i * 8) & (i < 3 ? 63u : 31u);
  for (unsigned i = 0; i < 32; i++) {
    const uint32_t color = regs->toon_table[i];
    for (unsigned c = 0; c < 3; c++) constants->toon[i][c] = expand(color >> (c * 5));
    constants->fog[i / 4][i & 3] = regs->fog_table[i] & 0x7fu;
  }
  for (unsigned i = 0; i < 8; i++) {
    const uint32_t color = regs->edge_color[i];
    for (unsigned c = 0; c < 3; c++) constants->edge[i][c] = expand(color >> (c * 5));
  }
}

static void copy_slots(uint8_t *to, const uint8_t *pointers, uint32_t used, uint32_t bytes) {
  for (unsigned slot = 0; used >> slot; slot++) {
    if (!(used >> slot & 1u)) continue;
    const uint8_t *from = read_pointer(pointers + slot * 8);
    if (from) memcpy(to + slot * bytes, from, bytes);
    else memset(to + slot * bytes, 0, bytes);
  }
}

static void build_scene(Gpu3dFrame *frame, const uint8_t *gpu) {
  const uint8_t *g3 = gpu + GPU_3D;
  const unsigned bank = (g3[G3_BANK] & 1u) ^ 1u;
  const CorePolygon *opaque = (const CorePolygon *)(g3 + G3_OPAQUE + bank * G3_POLYGON_BANK_BYTES);
  const CorePolygon *translucent = (const CorePolygon *)(g3 + G3_TRANSLUCENT + bank * G3_POLYGON_BANK_BYTES);
  uint32_t opaque_count = read32((const uint8_t *)opaque + G3_POLYGON_COUNT);
  uint32_t translucent_count = read32((const uint8_t *)translucent + G3_POLYGON_COUNT);
  if (opaque_count > BANK_POLYGONS) opaque_count = BANK_POLYGONS;
  if (translucent_count > BANK_POLYGONS) translucent_count = BANK_POLYGONS;
  const uint8_t parameters = g3[G3_SWAP_PARAMETERS];

  SceneBuilder scene = {
    .frame = frame,
    .vertices = (const CoreVertex *)(g3 + G3_VERTEX_BANK + bank * G3_VERTEX_BANK_BYTES),
    .corners = g_corners[bank],
  };
  if (parameters & 2u) {
    uint32_t count = read32((const uint8_t *)scene.vertices + BANK_VERTICES * sizeof(CoreVertex));
    if (count > BANK_VERTICES) count = BANK_VERTICES;
    scene.nearest = 0x1000000;
    for (uint32_t i = 0; i < count; i++)
      if (scene.corners[i].w >= 1 && scene.corners[i].w < scene.nearest) scene.nearest = scene.corners[i].w;
  }

  SceneRegs live;
  const SceneRegs *regs = &g_regs;
  if (!g_has_regs) {
    read_scene_regs(g3, &live);
    regs = &live;
  }
  scene.empty = !(regs->clear_color >> 16 & 31u);
  for (uint32_t i = 0; i < translucent_count && !scene.shadows; i++)
    scene.shadows = polygon_mode(&translucent[i]) == 3;
  add_opaque(&scene, opaque, opaque_count);
  add_translucent(&scene, translucent, translucent_count, parameters & 1u);
  set_constants(frame, g3, regs, &scene);
  copy_slots(frame->textures, gpu + GPU_TEXTURE, frame->texture_slots, 0x20000);
  copy_slots(frame->palettes, gpu + GPU_TEXTURE_PALETTE, frame->palette_slots, 0x4000);
  frame->scene = true;
}

static void frame_open(uint8_t *gpu) {
  g_core.frame_open(gpu);
  Gpu3dFrame *frame = &g_frames[write_bank()];
  const uint8_t *config = gpu - MACHINE_GPU + MACHINE_CONFIG;
  const bool enabled = __atomic_load_n(&g_scale, __ATOMIC_RELAXED) > 1 && __atomic_load_n(&g_has_memory, __ATOMIC_ACQUIRE);
  frame->serial = ++g_serial;
  frame->scene = false;
  frame->layered[0] = frame->layered[1] = false;
  frame->layer_mask[0] = frame->layer_mask[1] = 0;
  frame->vertex_count = frame->index_count = frame->draw_count = 0;
  frame->texture_slots = frame->palette_slots = 0;
  frame->capture.number = 0;
  frame->capture.from_picture = false;
  frame->blends_capture = 0;
  memset(frame->shows_capture, 0, sizeof(frame->shows_capture));
  g_captured_lines = 0;
  frame->bytes_per_pixel = (uint8_t)(read32(g_core.display + DISPLAY_COLOR_BITS) / 8);
  g_frame_complete = true;
  if (!enabled) { g_frame = NULL; g_write_bank = NULL; return; }
  const uint8_t *bank = read_pointer(g_core.display + write_bank() * 8);
  g_write_bank = bank;
  for (unsigned i = 0; i < 2; i++) {
    const uint8_t *output = read_pointer(gpu + GPU_ENGINE + i * GPU_ENGINE_BYTES + ENGINE_FRAMEBUFFER);
    frame->screen[i] = output && output >= bank + SCREEN_BYTES;
  }
  memset(frame->constants->lines, 0, sizeof(frame->constants->lines));

  const bool threaded = read32(config + CONFIG_THREADED_3D);
  bool drawn = threaded ? g_drawn >> 1 & 1u : g_drawn & 1u;
  /* A picture behind the 3D, with its own depth, is left to the core. */
  const uint32_t disp3dcnt = g_has_regs ? g_regs.disp3dcnt : read32(gpu + GPU_3D + G3_DISP3DCNT);
  const bool rear_picture = disp3dcnt & 0x4000u;
  if (rear_picture || read32(read_pointer(gpu) + BUS_DISPCAPCNT) >> 31) {
    g_wanted_frames = KEEP_FRAMES;
    if (!drawn) {
      /* The game has just started to need it. */
      if (threaded) {
        /* publish_3d only waits on busy; wait for a newly queued job to start first. */
        for (unsigned i = 0; i < 1000000u && __atomic_load_n(gpu + GPU_3D_PENDING, __ATOMIC_ACQUIRE); i++)
          sched_yield();
        g_core.publish_3d(gpu + GPU_PUBLISH); /* (waits for the thread) */
      }
      g_core.draw_3d(gpu, 0);
      if (threaded) g_core.publish_3d(gpu + GPU_PUBLISH);
      g_drawn = 3;
      drawn = true;
    }
  } else if (g_wanted_frames) {
    g_wanted_frames--;
  }
  g_frame_complete = frame->base_in_layers = drawn;
  g_frame = rear_picture ? NULL : frame;
}

/* At the start of the vertical blank's last lines, the core draws the 3D of
 * the next frame. */
static bool draws_3d(const uint8_t *gpu, uint32_t skip) {
  const unsigned scale = __atomic_load_n(&g_scale, __ATOMIC_RELAXED);
  if (scale > 1) {
    read_scene_regs(gpu + GPU_3D, &g_regs);
    g_has_regs = true;
  } else {
    g_has_regs = false;
  }
  const bool wanted = scale <= 1 || g_wanted_frames;
  g_drawn = g_drawn << 1 | (wanted && !skip);
  return wanted;
}

static void draw_3d(uint8_t *gpu, uint32_t skip) {
  if (draws_3d(gpu, skip)) g_core.draw_3d(gpu, skip);
}

static int draw_3d_threaded(uint8_t *gpu, uint32_t skip) {
  return draws_3d(gpu, skip) ? g_core.draw_3d_threaded(gpu, skip) : 0;
}

bool drastic_gpu3d_picture_complete(void) {
  if (__atomic_load_n(&g_wanted_frames, __ATOMIC_RELAXED) < 4) __atomic_store_n(&g_wanted_frames, 4, __ATOMIC_RELAXED);
  return __atomic_load_n(&g_picture_complete, __ATOMIC_ACQUIRE) ||
         __atomic_load_n(&g_waited, __ATOMIC_RELAXED) >= LONGEST_WAIT;
}

static uint8_t *lookup_3d_line(const uint8_t *gpu, uint32_t line) {
  return g_flat_line ? (uint8_t *)g_flat_line : g_core.lookup_line(gpu, line);
}

/* Per-line state that the core's line renderer advances in place. */
typedef struct {
  int64_t span_x[2];
  int64_t span_y[2];
  int32_t current[2][2];
  uint8_t affine_dirty[2];
  uint8_t window_flags;
} LineState;

static void save_line_state(const uint8_t *engine, LineState *state) {
  for (unsigned i = 0; i < 2; i++) {
    const uint8_t *bg = engine + ENGINE_BG + (2 + i) * BG_BYTES;
    memcpy(&state->span_x[i], bg + BG_SPAN_X, 8);
    memcpy(&state->span_y[i], bg + BG_SPAN_Y, 8);
    memcpy(state->current[i], bg + BG_CURRENT, 8);
    state->affine_dirty[i] = bg[BG_AFFINE_DIRTY];
  }
  state->window_flags = engine[ENGINE_WINDOW_FLAGS];
}

static void restore_line_state(uint8_t *engine, const LineState *state) {
  for (unsigned i = 0; i < 2; i++) {
    uint8_t *bg = engine + ENGINE_BG + (2 + i) * BG_BYTES;
    memcpy(bg + BG_SPAN_X, &state->span_x[i], 8);
    memcpy(bg + BG_SPAN_Y, &state->span_y[i], 8);
    memcpy(bg + BG_CURRENT, state->current[i], 8);
    bg[BG_AFFINE_DIRTY] = state->affine_dirty[i];
  }
  engine[ENGINE_WINDOW_FLAGS] = state->window_flags;
}

/* Draws a line again into one of the layers. */
static void draw_layer(uint8_t *engine, uint32_t line, unsigned layer, const LineState *saved) {
  restore_line_state(engine, saved);
  const unsigned index = engine[ENGINE_INDEX] & 1u;
  const uint8_t no_blending = engine[ENGINE_NO_BLENDING];
  engine[ENGINE_NO_BLENDING] = 1;
  g_core.render_line(engine, g_frame->layers[index] + (layer * GPU3D_LINES + line) * LAYER_STRIDE, line, NULL);
  engine[ENGINE_NO_BLENDING] = no_blending;
  __atomic_fetch_or(&g_frame->layer_mask[index], 1u << layer, __ATOMIC_RELAXED);
}

static void draw_3d_layer(uint8_t *engine, uint32_t line, unsigned layer, const LineState *saved) {
  g_flat_line = g_flat[layer];
  draw_layer(engine, line, layer, saved);
  g_flat_line = NULL;
}

/* A line that shows the 3D. Returns how to put it together. */
static uint32_t split_3d_line(uint8_t *engine, uint32_t line, const LineState *saved) {
  const uint32_t control = read32(engine + ENGINE_DISPCNT);
  const uint32_t blend = read16(engine + ENGINE_BLDCNT);
  const uint32_t others = (control >> 8 & 0x1eu) | 0x20u; /* what can be behind the 3D */
  const bool effects = (blend & 0xc0u) || engine[ENGINE_LINE_MODE + line];
  uint32_t flags = GPU3D_LINE_LAYERS;
  if (effects) draw_3d_layer(engine, line, GPU3D_LAYER_BLACK, saved);
  else flags |= GPU3D_LINE_KEY;
  draw_3d_layer(engine, line, GPU3D_LAYER_GREY, saved);
  if (!(blend >> 8 & others)) {
    flags |= GPU3D_LINE_NO_BLEND;
  } else if ((blend >> 8 & others) != others) {
    flags |= GPU3D_LINE_TEST_BLEND;
    draw_3d_layer(engine, line, GPU3D_LAYER_HALF, saved);
  }
  return flags;
}

static uint32_t brightness_flags(uint16_t bright) {
  const uint32_t mode = bright >> 14, factor = bright & 31u;
  if (mode != 1 && mode != 2) return 0;
  return (factor > 16 ? 16 : factor) << GPU3D_LINE_BRIGHT_SHIFT | (mode == 2 ? GPU3D_LINE_DOWN : 0);
}

/* The bank whose rows are the lines of the picture that starts at an offset in
 * video memory, or -1. */
static int bank_at(const uint8_t *gpu, uint32_t offset) {
  const uint8_t *data = read_pointer(gpu + GPU_SLOT_BASE + (offset >> 14 & 0x3ffu) * 8) + offset;
  for (unsigned bank = 0; bank < 4; bank++)
    if (data == read_pointer(gpu + GPU_BANK_DATA + bank * 8)) return (int)bank;
  return -1;
}

static bool row_is_captured(const uint8_t *gpu, unsigned bank, uint32_t line) {
  return g_banks[bank].number &&
         !memcmp(read_pointer(gpu + GPU_BANK_DATA + bank * 8) + line * ROW_BYTES, g_banks[bank].rows + line * ROW_BYTES, ROW_BYTES);
}

/* The bank that a line of an engine shows as it is, from a background or
 * sprites that are bitmaps, or -1. */
static int shown_bank(const uint8_t *engine, uint32_t line) {
  const uint8_t *gpu = read_pointer(engine);
  const uint32_t control = read32(engine + ENGINE_DISPCNT);
  const unsigned mode = control & 7u;
  if ((control >> 16 & 3u) != 1 || (control & 0x80u)) return -1;
  if (mode >= 3 && mode <= 5) {
    for (unsigned i = mode == 5 ? 2 : 3; i < 4; i++) {
      const uint8_t *bg = engine + ENGINE_BG + i * BG_BYTES;
      const uint32_t bg_control = read16(bg + BG_CONTROL);
      static const int16_t identity[4] = {0x100, 0, 0, 0x100};
      const int32_t position[2] = {0, (int32_t)line << 8};
      if (!(control >> (8 + i) & 1u) || (bg_control & 0xc084u) != 0x4084u ||
          memcmp(bg + BG_AFFINE, identity, sizeof(identity)) || memcmp(bg + BG_CURRENT, position, sizeof(position)))
        continue;
      const int bank = bank_at(gpu, (engine[ENGINE_INDEX] ? 0x200000u : 0) + (bg_control >> 8 & 31u) * 0x4000);
      if (bank >= 0 && row_is_captured(gpu, (unsigned)bank, line)) return bank;
    }
  }
  if (!(control & 0x1000u)) return -1;
  const uint8_t *window = read_pointer(engine + ENGINE_VRAM_WINDOW);
  const uint8_t *covering = read_pointer(engine + ENGINE_SPRITE_SCREEN);
  if (covering) {
    const int bank = bank_at(gpu, (uint32_t)(covering - window));
    return bank >= 0 && row_is_captured(gpu, (unsigned)bank, line) ? bank : -1;
  }
  if (!(engine[ENGINE_LINE_MODE + line] & 2u)) return -1;
  int bank = -1;
  for (unsigned priority = 0; priority < 4; priority++) {
    const unsigned count = engine[ENGINE_SPRITE_COUNT + priority * GPU3D_LINES + line];
    const uint8_t *list = engine + ENGINE_SPRITE_LIST + (priority * GPU3D_LINES + line) * 128;
    for (unsigned i = 0; i < count; i++) {
      const uint8_t *sprite = engine + ENGINE_SPRITE + list[i] * SPRITE_BYTES;
      if ((sprite[SPRITE_KIND] & 3u) != 2) continue;
      const int32_t x = (int16_t)read16(sprite + SPRITE_X), y = (int16_t)read16(sprite + SPRITE_Y);
      const int one = sprite[SPRITE_KIND] == 2 && read16(sprite + SPRITE_STRIDE) == ROW_BYTES
                          ? bank_at(gpu, (uint32_t)(read_pointer(sprite + SPRITE_DATA) - window) -
                                             (uint32_t)(y * ROW_BYTES + x * 2))
                          : -1;
      if (one < 0 || (bank >= 0 && one != bank)) return -1;
      bank = one;
    }
  }
  return bank >= 0 && row_is_captured(gpu, (unsigned)bank, line) ? bank : -1;
}

/* A line that shows a captured picture: the same with constants in its row. */
static uint32_t split_captured_line(uint8_t *engine, uint32_t line, unsigned bank, const LineState *saved) {
  static const struct { uint8_t layer; uint16_t color; } passes[3] = {
    {GPU3D_LAYER_BASE, 0}, {GPU3D_LAYER_BLACK, 0x8000}, {GPU3D_LAYER_GREY, 0xc210},
  };
  uint16_t *row = (uint16_t *)(read_pointer(read_pointer(engine) + GPU_BANK_DATA + bank * 8) + line * ROW_BYTES);
  uint16_t saved_row[GPU3D_WIDTH];
  memcpy(saved_row, row, sizeof(saved_row));
  for (unsigned i = 0; i < 3; i++) {
    for (unsigned x = 0; x < GPU3D_WIDTH; x++) row[x] = passes[i].color;
    core_video_memory_changed(row, sizeof(saved_row));
    draw_layer(engine, line, passes[i].layer, saved);
  }
  memcpy(row, saved_row, sizeof(saved_row));
  core_video_memory_changed(row, sizeof(saved_row));
  return GPU3D_LINE_LAYERS | GPU3D_LINE_CAPTURE | bank << GPU3D_LINE_BANK_SHIFT;
}

static void set_line(Gpu3dFrame *frame, unsigned picture, uint32_t line, uint32_t flags) {
  frame->constants->lines[picture][line / 4][line & 3] = flags;
}

/* Whether a capture covers the whole picture of a bank, from its start. */
static bool captures_bank(const uint8_t *gpu, const uint8_t *capture) {
  const uint32_t control = read32(read_pointer(gpu) + BUS_DISPCAPCNT);
  return capture && capture[CAPTURE_SOURCE_A] && capture[CAPTURE_SOURCE_B] != 4 &&
         read16(capture + CAPTURE_WIDTH) == GPU3D_WIDTH && capture[CAPTURE_HEIGHT] == GPU3D_LINES &&
         !(control >> 18 & 3u) && (!capture[CAPTURE_SOURCE_B] || !read32(capture + CAPTURE_READ_OFFSET));
}

static void start_capture(Gpu3dFrame *frame, const uint8_t *gpu, const uint8_t *capture) {
  const unsigned other = capture[CAPTURE_OTHER_BANK] & 3u;
  frame->capture.three_d = capture[CAPTURE_SOURCE_A] == 2;
  frame->capture.blend = capture[CAPTURE_BLEND];
  frame->capture.bank = capture[CAPTURE_BANK] & 3u;
  frame->capture.other = (uint8_t)other;
  frame->capture.eva = capture[CAPTURE_EVA];
  frame->capture.evb = capture[CAPTURE_EVB];
  frame->capture.from_picture = false;
  if (!frame->capture.blend) return;
  const uint8_t *data = read_pointer(gpu + GPU_BANK_DATA + other * 8);
  frame->blends_capture = g_banks[other].number;
  if (frame->blends_capture && !memcmp(data, g_banks[other].rows, sizeof(g_banks[other].rows))) return;
  frame->blends_capture = 0;
  frame->capture.from_picture = true;
  memcpy(frame->picture, data, GPU3D_LINES * ROW_BYTES);
}

static void render_line(uint8_t *engine, uint8_t *output, uint32_t line, uint8_t *capture) {
  Gpu3dFrame *frame = g_frame;
  if (!frame || line >= GPU3D_LINES) {
    g_core.render_line(engine, output, line, capture);
    return;
  }
  const uint8_t *gpu = read_pointer(engine);
  const unsigned index = engine[ENGINE_INDEX] & 1u;
  const uint8_t *framebuffer = read_pointer(engine + ENGINE_FRAMEBUFFER);
  if (g_write_bank && framebuffer && (unsigned)(framebuffer >= g_write_bank + SCREEN_BYTES) != frame->screen[index]) {
    /* A mid-frame display swap rerouted this engine to the other screen; leave
     * the line to the core so MASTER_BRIGHT stays intact on that screen and the
     * original screen keeps its own engine's pixels. */
    if (!index && (read32(engine + ENGINE_DISPCNT) & 0x30188u) == 0x10108u) g_wanted_frames = KEEP_FRAMES;
    g_core.render_line(engine, output, line, capture);
    return;
  }
  const uint32_t control = read32(engine + ENGINE_DISPCNT);
  const unsigned display = control >> 16 & 3u;
  const bool has_3d = !index && (control & 0x188u) == 0x108u;
  const bool captures = !index && captures_bank(gpu, capture);
  const bool captures_picture = captures && capture[CAPTURE_SOURCE_A] == 1;
  if (((has_3d && display == 1) || captures) && !frame->scene) build_scene(frame, gpu);
  if (captures && !line) start_capture(frame, gpu, capture);

  int memory_bank = -1; /* engine A showing a bank directly */
  if (!index && display == 2 && row_is_captured(gpu, control >> 18 & 3u, line)) memory_bank = (int)(control >> 18 & 3u);

  LineState saved;
  save_line_state(engine, &saved);
  const uint16_t bright = read16(engine + ENGINE_MASTER_BRIGHT);
  /* Without the core's 3D, its picture of such a line is the layer behind the
   * 3D, and its brightness is left to the GPU. */
  const bool behind = has_3d && display == 1 && !g_frame_complete;
  const uint8_t no_blending = engine[ENGINE_NO_BLENDING];
  if (behind) {
    memset(engine + ENGINE_MASTER_BRIGHT, 0, 2);
    engine[ENGINE_NO_BLENDING] = 1;
    g_flat_line = g_flat[GPU3D_LAYER_BASE];
  }
  g_core.render_line(engine, output, line, capture);
  if (behind) {
    g_flat_line = NULL;
    engine[ENGINE_NO_BLENDING] = no_blending;
  }

  if (captures) {
    const unsigned bank = frame->capture.bank;
    memcpy(g_banks[bank].rows + line * ROW_BYTES, read_pointer(gpu + GPU_BANK_DATA + bank * 8) + line * ROW_BYTES, ROW_BYTES);
    g_captured_lines++;
  }

  const int captured = memory_bank >= 0 ? -1 : shown_bank(engine, line);
  if ((has_3d && display == 1) || captures_picture || (captured >= 0 && !has_3d)) {
    /* The layers are drawn as if the display showed them, at full brightness. */
    const uint32_t graphics = (control & ~0x30000u) | 0x10000u;
    memset(engine + ENGINE_MASTER_BRIGHT, 0, 2);
    memcpy(engine + ENGINE_DISPCNT, &graphics, 4);
    uint32_t flags = GPU3D_LINE_LAYERS | GPU3D_LINE_KEY;
    if (has_3d) {
      if (!behind) draw_3d_layer(engine, line, GPU3D_LAYER_BASE, &saved);
      flags = split_3d_line(engine, line, &saved);
      frame->constants->scroll[line / 4][line & 3] =
          (int32_t)((uint32_t)read16(engine + ENGINE_BG + BG_HOFS) << 23) >> 23;
    } else if (captured >= 0) {
      flags = split_captured_line(engine, line, (unsigned)captured, &saved);
      frame->shows_capture[index][captured] = g_banks[captured].number;
    } else {
      /* Nothing in between: grey, without the key, is the same picture. */
      draw_layer(engine, line, GPU3D_LAYER_BASE, &saved);
      draw_layer(engine, line, GPU3D_LAYER_GREY, &saved);
    }
    memcpy(engine + ENGINE_MASTER_BRIGHT, &bright, 2);
    memcpy(engine + ENGINE_DISPCNT, &control, 4);
    if (captures_picture) set_line(frame, 2, line, flags);
    if (display == 1) {
      set_line(frame, index, line, flags | brightness_flags(bright));
      frame->layered[index] = true;
    }
  }
  if (memory_bank >= 0) {
    set_line(frame, 0, line, GPU3D_LINE_PLAIN | GPU3D_LINE_LAYERS | GPU3D_LINE_CAPTURE |
                                 (uint32_t)memory_bank << GPU3D_LINE_BANK_SHIFT | brightness_flags(bright));
    frame->shows_capture[0][memory_bank] = g_banks[memory_bank].number;
    frame->layered[0] = true;
  }
}

void drastic_gpu3d_flip(unsigned completed) {
  Gpu3dFrame *frame = g_frame;
  g_frame = NULL;
  g_has_regs = false;
  g_write_bank = NULL;
  const bool asked = __atomic_load_n(&g_wanted_frames, __ATOMIC_RELAXED) != 0;
  __atomic_store_n(&g_waited, g_frame_complete || !asked ? 0 : g_waited + 1, __ATOMIC_RELAXED);
  __atomic_store_n(&g_picture_complete, g_frame_complete && g_last_complete, __ATOMIC_RELEASE);
  g_last_complete = g_frame_complete;
  if (frame && g_captured_lines) {
    const bool whole = g_captured_lines == GPU3D_LINES;
    frame->capture.number = whole ? ++g_captures * 2 + frame->screen[0] : 0;
    g_banks[frame->capture.bank].number = frame->capture.number;
  }
  g_completed[completed] = frame && (frame->layered[0] || frame->layered[1] || frame->capture.number);
}

static void flip(void) {
  drastic_gpu3d_flip(write_bank());
  g_core.flip();
}

bool drastic_gpu3d_install(so_module *module) {
  (void)module;
  for (unsigned i = 0; i < GPU3D_WIDTH; i++) {
    g_flat[GPU3D_LAYER_BASE][i] = 0;
    g_flat[GPU3D_LAYER_BLACK][i] = 0x1f000000u;
    g_flat[GPU3D_LAYER_GREY][i] = 0x1f212121u;
    g_flat[GPU3D_LAYER_HALF][i] = 0x10000000u;
  }
  if (!core_patch_call(FRAME_OPEN_CALL, FRAME_OPEN, (void *)frame_open) ||
      !core_patch_call(FLIP_CALL, FLIP, (void *)flip) ||
      !core_patch_call(RENDER_LINE_CALL, RENDER_LINE, (void *)render_line) ||
      !core_patch_call(LOOKUP_3D_LINE_CALL, LOOKUP_3D_LINE, (void *)lookup_3d_line) ||
      !core_patch_call(ROUND_CORNERS_CALL, ROUND_CORNERS, (void *)round_corners) ||
      !core_patch_call(DRAW_3D_CALL, DRAW_3D, (void *)draw_3d) ||
      !core_patch_call(DRAW_3D_THREADED_CALL, DRAW_3D_THREADED, (void *)draw_3d_threaded))
    return false;
  g_core.display = core_patch_address(DISPLAY_STATE);
  g_core.frame_open = (void (*)(uint8_t *))core_patch_address(FRAME_OPEN);
  g_core.flip = (void (*)(void))core_patch_address(FLIP);
  g_core.render_line = (void (*)(uint8_t *, uint8_t *, uint32_t, uint8_t *))core_patch_address(RENDER_LINE);
  g_core.lookup_line = (uint8_t *(*)(const uint8_t *, uint32_t))core_patch_address(LOOKUP_3D_LINE);
  g_core.draw_3d = (void (*)(uint8_t *, uint32_t))core_patch_address(DRAW_3D);
  g_core.draw_3d_threaded = (int (*)(uint8_t *, uint32_t))core_patch_address(DRAW_3D_THREADED);
  g_core.publish_3d = (int (*)(uint8_t *))core_patch_address(PUBLISH_3D);
  g_picture_complete = g_last_complete = true;
  return true;
}

/* The parts of a frame that are in the renderer's memory. */
static size_t place_frame(Gpu3dFrame *frame, uint8_t *memory) {
  const size_t layers = GPU3D_LAYERS * GPU3D_LINES * LAYER_STRIDE;
  const struct { void *pointer; size_t bytes; } parts[] = {
    {&frame->constants, sizeof(Gpu3dConstants)},
    {&frame->vertices, GPU3D_MAX_VERTICES * sizeof(Gpu3dVertex)},
    {&frame->indices, GPU3D_MAX_INDICES * sizeof(uint16_t)},
    {&frame->textures, GPU3D_TEXTURE_BYTES},
    {&frame->palettes, GPU3D_PALETTE_BYTES},
    {&frame->layers[0], layers},
    {&frame->layers[1], layers},
    {&frame->picture, GPU3D_LINES * ROW_BYTES},
  };
  size_t used = 0;
  for (unsigned i = 0; i < sizeof(parts) / sizeof(*parts); i++) {
    uint8_t *at = memory ? memory + used : NULL;
    memcpy(parts[i].pointer, &at, sizeof(at));
    used += (parts[i].bytes + 0xfffu) & ~(size_t)0xfffu;
  }
  return used;
}

size_t drastic_gpu3d_memory_bytes(void) {
  Gpu3dFrame frame;
  return 2 * place_frame(&frame, NULL);
}

void drastic_gpu3d_set_memory(uint8_t *memory) {
  const size_t half = memory ? drastic_gpu3d_memory_bytes() / 2 : 0;
  if (!memory) __atomic_store_n(&g_has_memory, false, __ATOMIC_RELEASE);
  for (unsigned i = 0; i < 2; i++) place_frame(&g_frames[i], memory ? memory + i * half : NULL);
  if (memory) __atomic_store_n(&g_has_memory, true, __ATOMIC_RELEASE);
}

void drastic_gpu3d_set_scale(unsigned scale) {
  if (scale > GPU3D_MAX_SCALE) scale = GPU3D_MAX_SCALE;
  __atomic_store_n(&g_scale, scale, __ATOMIC_RELAXED);
}

unsigned drastic_gpu3d_scale(void) { return __atomic_load_n(&g_scale, __ATOMIC_RELAXED); }

const Gpu3dFrame *drastic_gpu3d_completed(unsigned bank) {
  return g_completed[bank & 1u] ? &g_frames[bank & 1u] : NULL;
}

void drastic_gpu3d_reset_captures(Gpu3dCaptures *captures) {
  for (unsigned i = 0; i < 4; i++) captures->picture[i] = (uint8_t)i;
  memset(captures->number, 0, sizeof(captures->number));
}

/* If the frame with a capture was never shown, a slightly older one of the
 * same screen takes its place. */
static bool has_capture(const Gpu3dCaptures *captures, unsigned bank, uint32_t number) {
  enum { OLDEST = 6 };
  const uint32_t age = number - captures->number[bank];
  return captures->number[bank] && !(age & 1u) && age <= OLDEST * 2;
}

unsigned drastic_gpu3d_plan(const Gpu3dFrame *frame, unsigned scale, Gpu3dCaptures *captures,
                            Gpu3dPicture pictures[3]) {
  Gpu3dConstants *constants = frame->constants;
  constants->size[0] = (float)(GPU3D_WIDTH * scale);
  constants->size[1] = (float)(GPU3D_LINES * scale);
  constants->size[2] = 1.f / constants->size[0];
  constants->size[3] = 1.f / constants->size[1];
  constants->depth[3] = (float)scale;

  unsigned count = 0;
  for (unsigned engine = 0; engine < 2; engine++) {
    bool ready = frame->layered[engine];
    for (unsigned bank = 0; bank < 4; bank++)
      if (frame->shows_capture[engine][bank] && !has_capture(captures, bank, frame->shows_capture[engine][bank]))
        ready = false;
    if (!ready) continue;
    Gpu3dPicture *picture = &pictures[count++];
    memset(picture, 0, sizeof(*picture));
    picture->target = picture->base = frame->screen[engine];
    picture->pass.engine = engine;
    picture->pass.base_in_layers = engine || frame->base_in_layers;
    memcpy(picture->pass.captured, captures->picture, sizeof(captures->picture));
  }

  if (!frame->capture.number ||
      (frame->blends_capture && !has_capture(captures, frame->capture.other, frame->blends_capture)))
    return count;
  Gpu3dPicture *picture = &pictures[count++];
  memset(picture, 0, sizeof(*picture));
  unsigned next = GPU3D_CAPTURES * (GPU3D_CAPTURES - 1) / 2;
  for (unsigned bank = 0; bank < 4; bank++) next -= captures->picture[bank];
  picture->target = (uint8_t)(GPU3D_TARGET_CAPTURE + next);
  picture->base = frame->screen[0];
  picture->pass.output = frame->capture.three_d ? 2 : 1;
  picture->pass.base_in_layers = frame->base_in_layers;
  if (frame->capture.blend)
    picture->pass.blend = 1u | (uint32_t)frame->capture.from_picture << 1 |
                          (uint32_t)captures->picture[frame->capture.other] << 4 |
                          (uint32_t)frame->capture.eva << 8 | (uint32_t)frame->capture.evb << 16;
  memcpy(picture->pass.captured, captures->picture, sizeof(captures->picture));
  captures->picture[frame->capture.bank] = (uint8_t)next;
  captures->number[frame->capture.bank] = frame->capture.number;
  return count;
}
