/* The GPU's 3D with Deko3D. */
#include "drastic_gpu3d_deko.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

#include "drastic_dksh.h"

#define GPU3D_SHADERS_DK
#include "gpu3d_shaders.h"

namespace {
enum {
  TEXTURE_MEMORY, PALETTE_MEMORY, PICTURE, LAYERS_A, LAYERS_B, /* uploaded */
  SCENE_COLOR, SCENE_ATTRIBUTES, SCENE_DEPTH, CAPTURED, SCREEN_TOP, SCREEN_BOTTOM,
  IMAGES,
  DESCRIPTOR_BASE = IMAGES,
  DESCRIPTORS = IMAGES + 2
};
enum { POLYGON_VERTEX, SOLID_FRAGMENT, BLEND_FRAGMENT, SCREEN_VERTEX, SCREEN_FRAGMENT, SHADERS };

constexpr unsigned kCpuGpu = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
constexpr unsigned kPassBytes = 256, kMaxPictures = 3;
/* What the rest of the frame's commands get after the 3D, and the most that a draw takes. */
constexpr unsigned kCommandReserve = 512 * 1024, kDrawBytes = 256;

struct Image {
  DkMemBlock memory;
  DkImage image;
  unsigned width;
};

struct Slot {
  DkMemBlock commands;
  unsigned command_bytes;
};

struct {
  DkDevice device;
  DkMemBlock frames, code, small; /* small: the slots' passes and descriptors */
  DkShader shaders[SHADERS];
  Image images[IMAGES];
  Slot slots[GPU3D_DEKO_SLOTS];
  unsigned scale, bytes_per_pixel;
  Gpu3dCaptures captures;
} g;

constexpr size_t align_up(size_t value, size_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

DkMemBlock allocate(size_t bytes, unsigned flags) {
  DkMemBlockMaker maker;
  dkMemBlockMakerDefaults(&maker, g.device, uint32_t(align_up(bytes, DK_MEMBLOCK_ALIGNMENT)));
  maker.flags = flags;
  return dkMemBlockTryCreate(&maker);
}

void release(DkMemBlock &memory) {
  if (memory) dkMemBlockDestroy(memory);
  memory = nullptr;
}

/* The passes of a slot, and behind them its descriptors. */
constexpr size_t kPasses = kMaxPictures * kPassBytes;
constexpr size_t kImageDescriptors = align_up(DESCRIPTORS * sizeof(DkImageDescriptor), DK_SAMPLER_DESCRIPTOR_ALIGNMENT);
constexpr size_t kSlotBytes = align_up(kPasses + kImageDescriptors + sizeof(DkSamplerDescriptor), 256);

bool create_image(unsigned index, DkImageFormat format, unsigned width, unsigned height, unsigned layers, unsigned flags) {
  Image &image = g.images[index];
  release(image.memory);
  DkImageLayoutMaker maker;
  dkImageLayoutMakerDefaults(&maker, g.device);
  maker.type = layers > 1 ? DkImageType_2DArray : DkImageType_2D;
  maker.format = format;
  maker.flags = flags;
  maker.dimensions[0] = width;
  maker.dimensions[1] = height;
  maker.dimensions[2] = layers > 1 ? layers : 0;
  DkImageLayout layout;
  dkImageLayoutInitialize(&layout, &maker);
  image.memory = allocate(dkImageLayoutGetSize(&layout), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
  if (!image.memory) return false;
  dkImageInitialize(&image.image, &layout, image.memory, 0);
  image.width = width;
  return true;
}

DkImageView view_of(unsigned index) {
  DkImageView view;
  dkImageViewDefaults(&view, &g.images[index].image);
  return view;
}

bool load_shaders() {
  struct Source { const uint8_t *data; size_t size; DkStage stage; };
  const Source sources[SHADERS] = {
    {gpu3d_dk_polygon_vertex, sizeof(gpu3d_dk_polygon_vertex), DkStage_Vertex},
    {gpu3d_dk_solid_fragment, sizeof(gpu3d_dk_solid_fragment), DkStage_Fragment},
    {gpu3d_dk_blend_fragment, sizeof(gpu3d_dk_blend_fragment), DkStage_Fragment},
    {gpu3d_dk_screen_vertex, sizeof(gpu3d_dk_screen_vertex), DkStage_Vertex},
    {gpu3d_dk_screen_fragment, sizeof(gpu3d_dk_screen_fragment), DkStage_Fragment},
  };
  size_t bytes = DK_SHADER_CODE_UNUSABLE_SIZE;
  for (const Source &source : sources) {
    if (!drastic_dksh_valid(source.data, source.size, source.stage)) return false;
    bytes += align_up(source.size, DK_SHADER_CODE_ALIGNMENT);
  }
  g.code = allocate(bytes, kCpuGpu | DkMemBlockFlags_Code);
  if (!g.code) return false;
  auto *code = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(g.code));
  uint32_t offset = 0;
  for (unsigned i = 0; i < SHADERS; i++) {
    DrasticDkshHeader header;
    std::memcpy(&header, sources[i].data, sizeof(header));
    std::memcpy(code + offset, sources[i].data + header.control_size, header.code_size);
    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, g.code, offset);
    maker.control = sources[i].data;
    dkShaderInitialize(&g.shaders[i], &maker);
    if (!dkShaderIsValid(&g.shaders[i]) || dkShaderGetStage(&g.shaders[i]) != sources[i].stage) return false;
    offset += uint32_t(align_up(header.code_size, DK_SHADER_CODE_ALIGNMENT));
  }
  return true;
}

void create_sampler(unsigned slot) {
  DkSampler sampler;
  dkSamplerDefaults(&sampler);
  for (auto &mode : sampler.wrapMode) mode = DkWrapMode_ClampToEdge;
  auto *descriptor = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(g.small)) + slot * kSlotBytes + kPasses + kImageDescriptors;
  dkSamplerDescriptorInitialize(reinterpret_cast<DkSamplerDescriptor *>(descriptor), &sampler);
}

bool set_scale(unsigned scale) {
  if (g.scale == scale) return true;
  const unsigned width = GPU3D_WIDTH * scale, height = GPU3D_LINES * scale;
  g.scale = 0;
  drastic_gpu3d_reset_captures(&g.captures);
  if (!create_image(SCENE_COLOR, DkImageFormat_RGBA8_Unorm, width, height, 1, DkImageFlags_UsageRender) ||
      !create_image(SCENE_ATTRIBUTES, DkImageFormat_RGBA8_Unorm, width, height, 1, DkImageFlags_UsageRender) ||
      !create_image(SCENE_DEPTH, DkImageFormat_ZF32_X24S8, width, height, 1, DkImageFlags_UsageRender) ||
      !create_image(CAPTURED, DkImageFormat_RGBA8_Unorm, width, height, GPU3D_CAPTURES, DkImageFlags_UsageRender) ||
      !create_image(SCREEN_TOP, DkImageFormat_RGBA8_Unorm, width, height, 1, DkImageFlags_UsageRender) ||
      !create_image(SCREEN_BOTTOM, DkImageFormat_RGBA8_Unorm, width, height, 1, DkImageFlags_UsageRender))
    return false;
  g.scale = scale;
  return true;
}

/* A slot's commands, of which the 3D's number depends on the scene. */
bool add_command_memory(DkCmdBuf commands, Slot &slot, const Gpu3dFrame *frame) {
  const unsigned bytes = unsigned(align_up(kCommandReserve + 64 * 1024 + frame->draw_count * kDrawBytes, 256 * 1024));
  if (slot.command_bytes < bytes) {
    release(slot.commands);
    slot.command_bytes = 0;
    slot.commands = allocate(bytes, kCpuGpu);
    if (!slot.commands) return false;
    slot.command_bytes = bytes;
  }
  dkCmdBufAddMemory(commands, slot.commands, 0, slot.command_bytes);
  return true;
}

uint32_t offset_of(const void *at) {
  return uint32_t(static_cast<const uint8_t *>(at) - static_cast<const uint8_t *>(dkMemBlockGetCpuAddr(g.frames)));
}

DkGpuAddr address_of(const void *at) { return dkMemBlockGetGpuAddr(g.frames) + offset_of(at); }

void flush(const void *at, size_t bytes) {
  if (bytes) dkMemBlockFlushCpuCache(g.frames, offset_of(at), uint32_t(bytes));
}

/* Copies the used ones of an image's equal parts, one below the other. */
void upload_parts(DkCmdBuf commands, unsigned index, const uint8_t *data, uint32_t used, unsigned rows,
                  unsigned row_bytes, unsigned part_bytes) {
  const DkImageView view = view_of(index);
  for (unsigned part = 0; used >> part; part++) {
    if (!(used >> part & 1u)) continue;
    const uint8_t *from = data + part * part_bytes;
    flush(from, part_bytes);
    const DkCopyBuf source{address_of(from), row_bytes, 0};
    const DkImageRect rect{0, part * rows, 0, g.images[index].width, rows, 1};
    dkCmdBufCopyBufferToImage(commands, &source, &view, &rect, 0);
  }
}

bool upload(DkCmdBuf commands, const Gpu3dFrame *frame) {
  if (g.bytes_per_pixel != frame->bytes_per_pixel) {
    const DkImageFormat format = frame->bytes_per_pixel == 2 ? DkImageFormat_BGR565_Unorm : DkImageFormat_RGBA8_Unorm;
    g.bytes_per_pixel = 0;
    for (unsigned i = LAYERS_A; i <= LAYERS_B; i++)
      if (!create_image(i, format, GPU3D_WIDTH, GPU3D_LINES * GPU3D_LAYERS, 1, 0)) return false;
    g.bytes_per_pixel = frame->bytes_per_pixel;
  }
  flush(frame->constants, sizeof(*frame->constants));
  if (frame->scene) {
    flush(frame->vertices, frame->vertex_count * sizeof(*frame->vertices));
    flush(frame->indices, frame->index_count * sizeof(*frame->indices));
    upload_parts(commands, TEXTURE_MEMORY, frame->textures, frame->texture_slots, 64, 2048, 0x20000);
    upload_parts(commands, PALETTE_MEMORY, frame->palettes, frame->palette_slots, 8, 2048, 0x4000);
  }
  for (unsigned engine = 0; engine < 2; engine++)
    upload_parts(commands, LAYERS_A + engine, frame->layers[engine], frame->layer_mask[engine], GPU3D_LINES,
                 GPU3D_WIDTH * 4, GPU3D_LINES * GPU3D_WIDTH * 4);
  if (frame->capture.from_picture)
    upload_parts(commands, PICTURE, frame->picture, 1, GPU3D_LINES, GPU3D_WIDTH * 2, GPU3D_LINES * GPU3D_WIDTH * 2);
  dkCmdBufBarrier(commands, DkBarrier_Full,
                  DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
  return true;
}

void bind_resources(DkCmdBuf commands, unsigned slot, const DkImageView base[2]) {
  const size_t offset = slot * kSlotBytes + kPasses;
  auto *descriptors = reinterpret_cast<DkImageDescriptor *>(static_cast<uint8_t *>(dkMemBlockGetCpuAddr(g.small)) + offset);
  for (unsigned i = 0; i < IMAGES; i++) {
    const DkImageView view = view_of(i);
    dkImageDescriptorInitialize(&descriptors[i], &view, false, false);
  }
  for (unsigned i = 0; i < 2; i++) dkImageDescriptorInitialize(&descriptors[DESCRIPTOR_BASE + i], &base[i], false, false);
  const DkGpuAddr address = dkMemBlockGetGpuAddr(g.small) + offset;
  dkCmdBufBindImageDescriptorSet(commands, address, DESCRIPTORS);
  dkCmdBufBindSamplerDescriptorSet(commands, address + kImageDescriptors, 1);
  dkCmdBufBarrier(commands, DkBarrier_None, DkInvalidateFlags_Descriptors);
}

void bind_textures(DkCmdBuf commands, const unsigned *images, unsigned count) {
  DkResHandle handles[8];
  for (unsigned i = 0; i < count; i++) handles[i] = dkMakeTextureHandle(images[i], 0);
  dkCmdBufBindTextures(commands, DkStage_Fragment, 0, handles, count);
}

void bind_shaders(DkCmdBuf commands, unsigned vertex, unsigned fragment) {
  const DkShader *shaders[] = {&g.shaders[vertex], &g.shaders[fragment]};
  dkCmdBufBindShaders(commands, DkStageFlag_GraphicsMask, shaders, 2);
}

void set_area(DkCmdBuf commands) {
  const DkViewport viewport{0, 0, float(GPU3D_WIDTH * g.scale), float(GPU3D_LINES * g.scale), 0, 1};
  const DkScissor scissor{0, 0, GPU3D_WIDTH * g.scale, GPU3D_LINES * g.scale};
  dkCmdBufSetViewports(commands, 0, &viewport, 1);
  dkCmdBufSetScissors(commands, 0, &scissor, 1);
}

void set_default_state(DkCmdBuf commands) {
  DkRasterizerState raster;
  dkRasterizerStateDefaults(&raster);
  raster.cullMode = DkFace_None;
  raster.depthBiasEnableMask = DkPolygonFlag_Fill;
  dkCmdBufBindRasterizerState(commands, &raster);
  dkCmdBufSetDepthBias(commands, 0, 0, 0);
  DkMultisampleState samples;
  dkMultisampleStateDefaults(&samples);
  dkCmdBufBindMultisampleState(commands, &samples);
  DkColorState color;
  dkColorStateDefaults(&color);
  dkCmdBufBindColorState(commands, &color);
  DkColorWriteState write;
  dkColorWriteStateDefaults(&write);
  dkCmdBufBindColorWriteState(commands, &write);
  DkDepthStencilState depth;
  dkDepthStencilStateDefaults(&depth);
  depth.depthTestEnable = depth.depthWriteEnable = false;
  dkCmdBufBindDepthStencilState(commands, &depth);
  dkCmdBufSetPrimitiveRestart(commands, false, 0);
  DkVtxAttribState attributes[5]{};
  const auto set = [&](unsigned index, size_t offset, DkVtxAttribSize size, DkVtxAttribType type) {
    attributes[index].offset = uint32_t(offset);
    attributes[index].size = size;
    attributes[index].type = type;
  };
  set(0, offsetof(Gpu3dVertex, x), DkVtxAttribSize_4x32, DkVtxAttribType_Float);
  set(1, offsetof(Gpu3dVertex, color), DkVtxAttribSize_1x32, DkVtxAttribType_Uint);
  set(2, offsetof(Gpu3dVertex, s), DkVtxAttribSize_2x16, DkVtxAttribType_Sint);
  set(3, offsetof(Gpu3dVertex, texture), DkVtxAttribSize_1x32, DkVtxAttribType_Uint);
  set(4, offsetof(Gpu3dVertex, attributes), DkVtxAttribSize_1x32, DkVtxAttribType_Uint);
  dkCmdBufBindVtxAttribState(commands, attributes, 5);
  const DkVtxBufferState buffer{sizeof(Gpu3dVertex), 0};
  dkCmdBufBindVtxBufferState(commands, &buffer, 1);
}

/* Blending and which colours are written. The colour's alpha is the largest
 * one; translucent pixels keep the attributes but for the fog, which needs both
 * to have it. */
void set_colors(DkCmdBuf commands, bool opaque, bool blend, bool color) {
  DkColorState state;
  dkColorStateDefaults(&state);
  state.blendEnableMask = opaque ? 1 : 3;
  dkCmdBufBindColorState(commands, &state);
  DkBlendState blends[2];
  for (auto &target : blends) dkBlendStateDefaults(&target);
  blends[0].srcColorBlendFactor = blend ? DkBlendFactor_SrcAlpha : DkBlendFactor_One;
  blends[0].dstColorBlendFactor = blend ? DkBlendFactor_InvSrcAlpha : DkBlendFactor_Zero;
  blends[0].alphaBlendOp = DkBlendOp_Max;
  blends[0].srcAlphaBlendFactor = blends[0].dstAlphaBlendFactor = DkBlendFactor_One;
  blends[1].srcColorBlendFactor = DkBlendFactor_Zero;
  blends[1].dstColorBlendFactor = DkBlendFactor_SrcColor;
  blends[1].srcAlphaBlendFactor = DkBlendFactor_Zero;
  blends[1].dstAlphaBlendFactor = DkBlendFactor_SrcAlpha;
  dkCmdBufBindBlendStates(commands, 0, blends, 2);
  DkColorWriteState write;
  dkColorWriteStateDefaults(&write);
  for (unsigned i = 0; i < 2; i++) dkColorWriteStateSetMask(&write, i, color ? DkColorMask_RGBA : 0);
  dkCmdBufBindColorWriteState(commands, &write);
}

void set_depth_stencil(DkCmdBuf commands, const Gpu3dDraw &draw) {
  static constexpr DkCompareOp depth_tests[] = {DkCompareOp_Greater, DkCompareOp_Gequal, DkCompareOp_Equal};
  DkDepthStencilState state;
  dkDepthStencilStateDefaults(&state);
  state.depthWriteEnable = draw.depth_write;
  state.depthCompareOp = draw.kind == GPU3D_DRAW_SHADOW_SELF ? DkCompareOp_Always : depth_tests[draw.depth_equal];
  state.stencilTestEnable = true;
  DkStencilOp pass = DkStencilOp_Replace, depth_fail = DkStencilOp_Keep;
  DkCompareOp compare = DkCompareOp_NotEqual;
  switch (draw.kind) {
  case GPU3D_DRAW_OPAQUE:
    compare = DkCompareOp_Always;
    break;
  case GPU3D_DRAW_SHADOW_MASK:
    compare = DkCompareOp_Always;
    pass = DkStencilOp_Keep;
    depth_fail = DkStencilOp_Replace;
    break;
  case GPU3D_DRAW_SHADOW_SELF:
  case GPU3D_DRAW_SHADOW:
    compare = DkCompareOp_Equal;
    pass = DkStencilOp_Zero;
    break;
  default:
    break;
  }
  state.stencilFrontCompareOp = state.stencilBackCompareOp = compare;
  state.stencilFrontPassOp = state.stencilBackPassOp = pass;
  state.stencilFrontDepthFailOp = state.stencilBackDepthFailOp = depth_fail;
  dkCmdBufBindDepthStencilState(commands, &state);
  dkCmdBufSetStencil(commands, DkFace_FrontAndBack, draw.stencil_write, draw.stencil, draw.stencil_test);
}

void draw_scene(DkCmdBuf commands, const Gpu3dFrame *frame) {
  const DkImageView color = view_of(SCENE_COLOR), attributes = view_of(SCENE_ATTRIBUTES), depth = view_of(SCENE_DEPTH);
  const DkImageView *targets[] = {&color, &attributes};
  dkCmdBufBindRenderTargets(commands, targets, 2, &depth);
  set_area(commands);
  dkCmdBufClearColor(commands, 0, DkColorMask_RGBA, frame->clear_color);
  const float clear_attributes[4] = {float(frame->clear_id) / 255.f, 0, frame->clear_fog ? 1.f : 0.f, 1};
  dkCmdBufClearColor(commands, 1, DkColorMask_RGBA, clear_attributes);
  dkCmdBufClearDepthStencil(commands, true, frame->clear_depth, 0xff, frame->clear_stencil);
  if (!frame->draw_count) return;

  static constexpr unsigned images[] = {TEXTURE_MEMORY, PALETTE_MEMORY};
  bind_textures(commands, images, 2);
  const DkBufExtents vertices{address_of(frame->vertices), uint32_t(frame->vertex_count * sizeof(Gpu3dVertex))};
  dkCmdBufBindVtxBuffers(commands, 0, &vertices, 1);
  dkCmdBufBindIdxBuffer(commands, DkIdxFormat_Uint16, address_of(frame->indices));

  unsigned colors = ~0u, bias = ~0u;
  for (uint32_t i = 0; i < frame->draw_count; i++) {
    const Gpu3dDraw &draw = frame->draws[i];
    if (draw.kind == GPU3D_DRAW_SHADOW_CLEAR) {
      dkCmdBufClearDepthStencil(commands, false, 0, draw.stencil_write, 0);
      continue;
    }
    const bool opaque = draw.kind == GPU3D_DRAW_OPAQUE;
    const bool blend = draw.kind == GPU3D_DRAW_TRANSLUCENT || draw.kind == GPU3D_DRAW_SHADOW;
    const bool color_written = draw.kind != GPU3D_DRAW_SHADOW_MASK && draw.kind != GPU3D_DRAW_SHADOW_SELF;
    if (const unsigned wanted = opaque | blend << 1 | color_written << 2; wanted != colors) {
      colors = wanted;
      bind_shaders(commands, POLYGON_VERTEX, opaque ? SOLID_FRAGMENT : BLEND_FRAGMENT);
      set_colors(commands, opaque, blend, color_written);
    }
    if (const unsigned wanted = draw.depth_equal == 1; wanted != bias) {
      bias = wanted;
      dkCmdBufSetDepthBias(commands, bias ? 8.f : 0.f, 0, 0);
    }
    set_depth_stencil(commands, draw);
    dkCmdBufDrawIndexed(commands, draw.lines ? DkPrimitive_Lines : DkPrimitive_Triangles, draw.count, 1, draw.first, 0, 0);
  }
  set_default_state(commands);
}
} // namespace

bool drastic_gpu3d_deko_init(DkDevice device) {
  g = {};
  g.device = device;
  g.frames = allocate(drastic_gpu3d_memory_bytes(), DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
  g.small = allocate(GPU3D_DEKO_SLOTS * kSlotBytes, kCpuGpu);
  if (!g.frames || !g.small || !load_shaders() ||
      !create_image(TEXTURE_MEMORY, DkImageFormat_R32_Uint, 512, 256, 1, 0) ||
      !create_image(PALETTE_MEMORY, DkImageFormat_R32_Uint, 512, 48, 1, 0) ||
      !create_image(PICTURE, DkImageFormat_R16_Uint, GPU3D_WIDTH, GPU3D_LINES, 1, 0)) {
    drastic_gpu3d_deko_shutdown();
    return false;
  }
  for (unsigned slot = 0; slot < GPU3D_DEKO_SLOTS; slot++) create_sampler(slot);
  auto *memory = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(g.frames));
  std::memset(memory, 0, drastic_gpu3d_memory_bytes());
  drastic_gpu3d_set_memory(memory);
  return true;
}

void drastic_gpu3d_deko_shutdown(void) {
  if (!g.device) return;
  drastic_gpu3d_set_memory(nullptr);
  for (auto &image : g.images) release(image.memory);
  for (auto &slot : g.slots) release(slot.commands);
  release(g.frames);
  release(g.small);
  release(g.code);
  g = {};
}

bool drastic_gpu3d_deko_draw(DkCmdBuf commands, unsigned slot, const Gpu3dFrame *frame,
                             const DkImageView base[2], unsigned scale, const DkImage *screens[2]) {
  screens[0] = screens[1] = nullptr;
  if (!g.device || slot >= GPU3D_DEKO_SLOTS || !set_scale(scale)) return false;
  Gpu3dPicture pictures[kMaxPictures];
  const unsigned count = drastic_gpu3d_plan(frame, scale, &g.captures, pictures);
  auto *passes = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(g.small)) + slot * kSlotBytes;
  for (unsigned i = 0; i < count; i++) std::memcpy(passes + i * kPassBytes, &pictures[i].pass, sizeof(pictures[i].pass));
  if (!add_command_memory(commands, g.slots[slot], frame) || !upload(commands, frame)) return false;
  bind_resources(commands, slot, base);
  set_default_state(commands);
  const DkBufExtents constants{address_of(frame->constants), uint32_t(align_up(sizeof(Gpu3dConstants), 256))};
  dkCmdBufBindUniformBuffers(commands, DkStage_Fragment, 0, &constants, 1);
  if (frame->scene) {
    draw_scene(commands, frame);
    dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_Image);
  }

  const DkBufExtents vertices{address_of(frame->vertices), 3 * sizeof(Gpu3dVertex)};
  dkCmdBufBindVtxBuffers(commands, 0, &vertices, 1);
  if (count) bind_shaders(commands, SCREEN_VERTEX, SCREEN_FRAGMENT);
  for (unsigned i = 0; i < count; i++) {
    const Gpu3dPicture &picture = pictures[i];
    DkImageView target;
    if (picture.target < GPU3D_TARGET_CAPTURE) {
      target = view_of(SCREEN_TOP + picture.target);
      screens[picture.target] = &g.images[SCREEN_TOP + picture.target].image;
    } else {
      target = view_of(CAPTURED);
      target.type = DkImageType_2D;
      target.layerOffset = uint16_t(picture.target - GPU3D_TARGET_CAPTURE);
      target.layerCount = 1;
    }
    const DkImageView *targets[] = {&target};
    dkCmdBufBindRenderTargets(commands, targets, 1, nullptr);
    set_area(commands);
    const unsigned images[] = {
      SCENE_COLOR, SCENE_ATTRIBUTES, SCENE_DEPTH, unsigned(DESCRIPTOR_BASE + picture.base),
      LAYERS_A + picture.pass.engine, CAPTURED, PICTURE,
    };
    bind_textures(commands, images, sizeof(images) / sizeof(*images));
    const DkBufExtents pass{dkMemBlockGetGpuAddr(g.small) + slot * kSlotBytes + i * kPassBytes, kPassBytes};
    dkCmdBufBindUniformBuffers(commands, DkStage_Fragment, 1, &pass, 1);
    dkCmdBufDraw(commands, DkPrimitive_Triangles, 3, 1, 0, 0);
    dkCmdBufBarrier(commands, DkBarrier_Fragments, DkInvalidateFlags_Image);
  }
  return true;
}
