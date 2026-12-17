/* SPDX-License-Identifier: GPL-3.0-or-later AND MIT */
#include "drastic_mako_deko.h"
#include "mako_deko_shaders.h"
#include "mako_smaa_tables.h"
#include "../drastic_dksh.h"

#include <deko3d.hpp>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

constexpr unsigned kCpuGpu = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
constexpr uint32_t kUniformRingSlots = 4;

// Image descriptor layout:
// 0: src (sampled)
// 1: edges (sampled), 2: edges (storage)
// 3: weights (sampled), 4: weights (storage)
// 5: smaa_out (sampled), 6: smaa_out (storage)
// 7: scale_out (storage)
// 8: smaa_area (sampled)
// 9: smaa_search (sampled)
constexpr uint32_t kImageDescCount = 10;
// Sampler descriptor layout: 0 = nearest, 1 = linear
constexpr uint32_t kSamplerDescCount = 2;

struct MakoScaleCB {
  int32_t src_offset[2];
  int32_t src_size[2];
  int32_t dst_size[2];
  float sharpness;
  float pad0;
};

size_t align_up(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

struct DkTex {
  dk::UniqueMemBlock memory;
  DkImage image{};
  uint32_t width = 0;
  uint32_t height = 0;

  void reset() {
    memory = {};
    image = {};
    width = 0;
    height = 0;
  }
};

} // namespace

struct DrasticDekoMako::State {
  DkDevice device{};
  DkQueue queue{};

  dk::UniqueMemBlock code_memory;
  DkShader sh_scale{};
  DkShader sh_smaa_edges{};
  DkShader sh_smaa_weights{};
  DkShader sh_smaa_blend{};

  dk::UniqueMemBlock descriptor_memory;
  dk::UniqueMemBlock uniform_memory;
  uint32_t uniform_cursor = 0;

  DkTex src_copy;
  DkTex smaa_edges;
  DkTex smaa_weights;
  DkTex smaa_out;
  DkTex scale_out;
  DkTex smaa_area;
  DkTex smaa_search;

  bool luts_ready = false;
  bool failed = false;

  dk::UniqueMemBlock alloc_block(size_t size, unsigned flags) {
    size = align_up(size, DK_MEMBLOCK_ALIGNMENT);
    if (!size || size > UINT32_MAX) return {};
    return dk::MemBlockMaker{device, uint32_t(size)}.setFlags(flags).create();
  }

  bool create_tex(DkTex &tex, uint32_t w, uint32_t h, DkImageFormat fmt, unsigned flags) {
    tex.reset();
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, device);
    lm.format = fmt;
    lm.flags = flags;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    tex.memory = alloc_block(dkImageLayoutGetSize(&layout),
                             DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (!tex.memory) return false;
    dkImageInitialize(&tex.image, &layout, tex.memory, 0);
    tex.width = w;
    tex.height = h;
    return true;
  }

  bool upload_rgba8(DkTex &tex, const uint8_t *rgba) {
    const size_t bytes = size_t(tex.width) * tex.height * 4;
    auto staging = alloc_block(bytes, kCpuGpu);
    auto cmd_mem = alloc_block(16384, kCpuGpu);
    if (!staging || !cmd_mem) return false;
    std::memcpy(staging.getCpuAddr(), rgba, bytes);
    DkCmdBufMaker cm;
    dkCmdBufMakerDefaults(&cm, device);
    DkCmdBuf cmd = dkCmdBufCreate(&cm);
    if (!cmd) return false;
    dkCmdBufAddMemory(cmd, cmd_mem, 0, 16384);
    DkCopyBuf src{staging.getGpuAddr(), tex.width * 4u, tex.height};
    DkImageView dst;
    dkImageViewDefaults(&dst, &tex.image);
    DkImageRect rect{0, 0, 0, tex.width, tex.height, 1};
    dkCmdBufCopyBufferToImage(cmd, &src, &dst, &rect, 0);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(cmd));
    dkQueueWaitIdle(queue);
    dkCmdBufDestroy(cmd);
    return true;
  }

  bool init_shaders_and_descriptors() {
    struct Blob {
      const uint8_t *data;
      size_t size;
      DkShader *out;
    };
    const Blob blobs[] = {
      {mako_dk_scale, sizeof(mako_dk_scale), &sh_scale},
      {mako_dk_smaa_edges, sizeof(mako_dk_smaa_edges), &sh_smaa_edges},
      {mako_dk_smaa_weights, sizeof(mako_dk_smaa_weights), &sh_smaa_weights},
      {mako_dk_smaa_blend, sizeof(mako_dk_smaa_blend), &sh_smaa_blend},
    };
    size_t offsets[4]{};
    size_t total_code = 0;
    for (int i = 0; i < 4; ++i) {
      if (!drastic_dksh_valid(blobs[i].data, blobs[i].size, 5)) {
        std::printf("MAKO Deko3D: invalid compute DKSH blob %d\n", i);
        return false;
      }
      DrasticDkshHeader hdr;
      std::memcpy(&hdr, blobs[i].data, sizeof(hdr));
      total_code = align_up(total_code, DK_SHADER_CODE_ALIGNMENT);
      offsets[i] = total_code;
      total_code += hdr.code_size + DK_SHADER_CODE_UNUSABLE_SIZE;
    }
    code_memory = alloc_block(total_code, kCpuGpu | DkMemBlockFlags_Code);
    if (!code_memory) return false;
    for (int i = 0; i < 4; ++i) {
      DrasticDkshHeader hdr;
      std::memcpy(&hdr, blobs[i].data, sizeof(hdr));
      std::memcpy(static_cast<uint8_t *>(code_memory.getCpuAddr()) + offsets[i],
                  blobs[i].data + hdr.control_size, hdr.code_size);
      DkShaderMaker sm;
      dkShaderMakerDefaults(&sm, code_memory, uint32_t(offsets[i]));
      sm.control = blobs[i].data;
      dkShaderInitialize(blobs[i].out, &sm);
      if (!dkShaderIsValid(blobs[i].out) || dkShaderGetStage(blobs[i].out) != DkStage_Compute)
        return false;
    }

    const size_t desc_bytes =
        kImageDescCount * sizeof(DkImageDescriptor) + kSamplerDescCount * sizeof(DkSamplerDescriptor);
    descriptor_memory = alloc_block(desc_bytes, kCpuGpu);
    uniform_memory = alloc_block(kUniformRingSlots * DK_UNIFORM_BUF_ALIGNMENT, kCpuGpu);
    if (!descriptor_memory || !uniform_memory) return false;

    std::memset(descriptor_memory.getCpuAddr(), 0, desc_bytes);
    auto *samplers = reinterpret_cast<DkSamplerDescriptor *>(
        static_cast<uint8_t *>(descriptor_memory.getCpuAddr()) +
        kImageDescCount * sizeof(DkImageDescriptor));
    for (uint32_t i = 0; i < kSamplerDescCount; ++i) {
      DkSampler s;
      dkSamplerDefaults(&s);
      s.minFilter = s.magFilter = (i == 1) ? DkFilter_Linear : DkFilter_Nearest;
      s.wrapMode[0] = s.wrapMode[1] = s.wrapMode[2] = DkWrapMode_ClampToEdge;
      dkSamplerDescriptorInitialize(&samplers[i], &s);
    }
    return true;
  }

  void write_desc(uint32_t slot, const DkImage &img, bool storage) {
    auto *table = static_cast<DkImageDescriptor *>(descriptor_memory.getCpuAddr());
    DkImageView view;
    dkImageViewDefaults(&view, &img);
    dkImageDescriptorInitialize(&table[slot], &view, storage, false);
  }

  bool ensure_luts() {
    if (luts_ready) return true;
    const uint32_t aw = mako::layer::embedded::smaaAreaTableWidth;
    const uint32_t ah = mako::layer::embedded::smaaAreaTableHeight;
    if (!create_tex(smaa_area, aw, ah, DkImageFormat_RGBA8_Unorm, DkImageFlags_Usage2DEngine))
      return false;
    {
      std::vector<uint8_t> rgba(size_t(aw) * ah * 4u);
      const auto &src = mako::layer::embedded::smaaAreaTable;
      for (uint32_t i = 0; i < aw * ah; ++i) {
        rgba[i * 4u + 0u] = src[i * 2u + 0u];
        rgba[i * 4u + 1u] = src[i * 2u + 1u];
        rgba[i * 4u + 2u] = 0u;
        rgba[i * 4u + 3u] = 255u;
      }
      if (!upload_rgba8(smaa_area, rgba.data())) return false;
    }

    const uint32_t sw = mako::layer::embedded::smaaSearchTableWidth;
    const uint32_t sh = mako::layer::embedded::smaaSearchTableHeight;
    if (!create_tex(smaa_search, sw, sh, DkImageFormat_RGBA8_Unorm, DkImageFlags_Usage2DEngine))
      return false;
    {
      std::vector<uint8_t> rgba(size_t(sw) * sh * 4u);
      const auto &src = mako::layer::embedded::smaaSearchTable;
      for (uint32_t i = 0; i < sw * sh; ++i) {
        rgba[i * 4u + 0u] = src[i];
        rgba[i * 4u + 1u] = 0u;
        rgba[i * 4u + 2u] = 0u;
        rgba[i * 4u + 3u] = 255u;
      }
      if (!upload_rgba8(smaa_search, rgba.data())) return false;
    }
    write_desc(8, smaa_area.image, false);
    write_desc(9, smaa_search.image, false);
    luts_ready = true;
    return true;
  }

  bool ensure_targets(uint32_t w, uint32_t h, bool need_smaa, bool need_scaler) {
    const unsigned flags = DkImageFlags_UsageLoadStore | DkImageFlags_Usage2DEngine;
    bool rebuilt = false;
    auto check = [&](DkTex &t) -> bool {
      if (t.memory && t.width == w && t.height == h) return true;
      rebuilt = true;
      return create_tex(t, w, h, DkImageFormat_RGBA8_Unorm, flags);
    };
    if (!check(src_copy)) return false;
    if (need_smaa) {
      if (!ensure_luts()) return false;
      if (!check(smaa_edges) || !check(smaa_weights) || !check(smaa_out)) return false;
    }
    if (need_scaler) {
      if (!check(scale_out)) return false;
    }
    if (rebuilt) {
      write_desc(0, src_copy.image, false);
      if (smaa_edges.memory) {
        write_desc(1, smaa_edges.image, false);
        write_desc(2, smaa_edges.image, true);
      }
      if (smaa_weights.memory) {
        write_desc(3, smaa_weights.image, false);
        write_desc(4, smaa_weights.image, true);
      }
      if (smaa_out.memory) {
        write_desc(5, smaa_out.image, false);
        write_desc(6, smaa_out.image, true);
      }
      if (scale_out.memory) {
        write_desc(7, scale_out.image, true);
      }
    }
    return true;
  }
};

DrasticDekoMako::DrasticDekoMako(std::unique_ptr<State> state) : state_(std::move(state)) {}
DrasticDekoMako::~DrasticDekoMako() = default;

std::unique_ptr<DrasticDekoMako> DrasticDekoMako::create(DkDevice device, DkQueue queue) {
  if (!device || !queue) return {};
  auto s = std::make_unique<State>();
  s->device = device;
  s->queue = queue;
  if (!s->init_shaders_and_descriptors()) return {};
  return std::unique_ptr<DrasticDekoMako>(new DrasticDekoMako(std::move(s)));
}

bool DrasticDekoMako::apply(DkCmdBuf cmd, const DkImage *target, uint32_t width, uint32_t height,
                            bool smaa_enabled, bool scaler_enabled, float sharpness) {
  if (!state_ || state_->failed || !cmd || !target || !width || !height) return false;
  if (!smaa_enabled && !scaler_enabled) return false;

  auto &s = *state_;
  if (!s.ensure_targets(width, height, smaa_enabled, scaler_enabled)) {
    s.failed = true;
    return false;
  }

  const uint32_t gx = (width + 7u) / 8u;
  const uint32_t gy = (height + 7u) / 8u;
  const DkImageRect rect{0, 0, 0, width, height, 1};

  // Copy rendered scene into src_copy (2D engine blit).
  DkImageView target_view, src_view;
  dkImageViewDefaults(&target_view, target);
  dkImageViewDefaults(&src_view, &s.src_copy.image);
  dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
  dkCmdBufBlitImage(cmd, &target_view, &rect, &src_view, &rect, 0, 0);
  dkCmdBufBarrier(cmd, DkBarrier_Full,
                  DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_Shader);

  dkCmdBufBindImageDescriptorSet(cmd, s.descriptor_memory.getGpuAddr(), kImageDescCount);
  dkCmdBufBindSamplerDescriptorSet(
      cmd,
      s.descriptor_memory.getGpuAddr() + kImageDescCount * sizeof(DkImageDescriptor),
      kSamplerDescCount);

  uint32_t current_sampled_desc = 0; // src_copy
  const DkImage *result_image = &s.src_copy.image;

  if (smaa_enabled) {
    // Pass 1: Edge detection (src point -> edges storage)
    const DkResHandle src_pt = dkMakeTextureHandle(0, 0);
    const DkResHandle edges_st = dkMakeImageHandle(2);
    const DkShader *sh = &s.sh_smaa_edges;
    dkCmdBufBindShaders(cmd, DkStageFlag_Compute, &sh, 1);
    dkCmdBufBindTextures(cmd, DkStage_Compute, 0, &src_pt, 1);
    dkCmdBufBindImages(cmd, DkStage_Compute, 0, &edges_st, 1);
    dkCmdBufDispatchCompute(cmd, gx, gy, 1);
    dkCmdBufBarrier(cmd, DkBarrier_Primitives, DkInvalidateFlags_Image);

    // Pass 2: Blending weights (edges lin, area lin, search pt -> weights storage)
    const DkResHandle w_texs[3] = {
      dkMakeTextureHandle(1, 1),
      dkMakeTextureHandle(8, 1),
      dkMakeTextureHandle(9, 0),
    };
    const DkResHandle weights_st = dkMakeImageHandle(4);
    sh = &s.sh_smaa_weights;
    dkCmdBufBindShaders(cmd, DkStageFlag_Compute, &sh, 1);
    dkCmdBufBindTextures(cmd, DkStage_Compute, 0, w_texs, 3);
    dkCmdBufBindImages(cmd, DkStage_Compute, 0, &weights_st, 1);
    dkCmdBufDispatchCompute(cmd, gx, gy, 1);
    dkCmdBufBarrier(cmd, DkBarrier_Primitives, DkInvalidateFlags_Image);

    // Pass 3: Neighborhood blending (src lin, weights lin -> smaa_out storage)
    const DkResHandle b_texs[2] = {
      dkMakeTextureHandle(0, 1),
      dkMakeTextureHandle(3, 1),
    };
    const DkResHandle out_st = dkMakeImageHandle(6);
    sh = &s.sh_smaa_blend;
    dkCmdBufBindShaders(cmd, DkStageFlag_Compute, &sh, 1);
    dkCmdBufBindTextures(cmd, DkStage_Compute, 0, b_texs, 2);
    dkCmdBufBindImages(cmd, DkStage_Compute, 0, &out_st, 1);
    dkCmdBufDispatchCompute(cmd, gx, gy, 1);
    dkCmdBufBarrier(cmd, DkBarrier_Primitives, DkInvalidateFlags_Image);

    current_sampled_desc = 5; // smaa_out
    result_image = &s.smaa_out.image;
  }

  if (scaler_enabled) {
    const uint32_t u_slot = s.uniform_cursor++ % kUniformRingSlots;
    const uint32_t u_offset = u_slot * DK_UNIFORM_BUF_ALIGNMENT;
    const MakoScaleCB cb = {
      {0, 0},
      {int32_t(width), int32_t(height)},
      {int32_t(width), int32_t(height)},
      std::clamp(sharpness, 0.0f, 1.0f),
      0.0f,
    };
    std::memcpy(static_cast<uint8_t *>(s.uniform_memory.getCpuAddr()) + u_offset, &cb, sizeof(cb));

    const DkResHandle in_lin = dkMakeTextureHandle(current_sampled_desc, 1);
    const DkResHandle out_st = dkMakeImageHandle(7);
    const DkBufExtents ubo{s.uniform_memory.getGpuAddr() + u_offset, DK_UNIFORM_BUF_ALIGNMENT};
    const DkShader *sh = &s.sh_scale;
    dkCmdBufBindShaders(cmd, DkStageFlag_Compute, &sh, 1);
    dkCmdBufBindTextures(cmd, DkStage_Compute, 0, &in_lin, 1);
    dkCmdBufBindImages(cmd, DkStage_Compute, 0, &out_st, 1);
    dkCmdBufBindUniformBuffers(cmd, DkStage_Compute, 0, &ubo, 1);
    dkCmdBufDispatchCompute(cmd, gx, gy, 1);
    dkCmdBufBarrier(cmd, DkBarrier_Primitives, DkInvalidateFlags_Image);

    result_image = &s.scale_out.image;
  }

  // Blit final post-processed image back into target.
  DkImageView result_view;
  dkImageViewDefaults(&result_view, result_image);
  dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
  dkCmdBufBlitImage(cmd, &result_view, &rect, &target_view, &rect, 0, 0);
  dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
  return true;
}
