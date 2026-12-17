/* SPDX-License-Identifier: GPL-3.0-or-later AND MIT */
/*
 * Self-contained Deko3D compute post-processor for open MAKO SMAA 1x HIGH (MIT)
 * and MAKO Spatial Scaler 1:1 sharpened reconstruction (GPL-3.0-or-later).
 * Operates completely independently of Lossless.dll and LSFG.
 */
#pragma once

#include <deko3d.h>
#include <cstdint>
#include <memory>

class DrasticDekoMako {
public:
  static std::unique_ptr<DrasticDekoMako> create(DkDevice device, DkQueue queue);
  ~DrasticDekoMako();

  /* Runs enabled MAKO passes on `target` (width x height RGBA8_Unorm, must have
   * Usage2DEngine) in place via `cmd`. Caller must restore graphics descriptors
   * and render target after this returns true. */
  bool apply(DkCmdBuf cmd, const DkImage *target, uint32_t width, uint32_t height,
             bool smaa_enabled, bool scaler_enabled, float sharpness);

private:
  struct State;
  explicit DrasticDekoMako(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};
