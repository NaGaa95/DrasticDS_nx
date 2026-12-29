/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <deko3d.h>
#include <cstdint>
#include <memory>
#include <string>

/* Borrows the renderer's device and command queue. The caller drains the
 * queue before destroying this object. All GPU resources are preallocated;
 * record() never compiles, allocates, waits or submits commands. */
class DrasticDekoLsfg {
public:
  static constexpr unsigned kMaxGeneratedFrames = 3;

  /* Prepares or validates the on-disk DKSH shader cache for (performance, lsfg4, dll_path).
   * LSFG 4 needs the Lossless.dll of Lossless Scaling 3.3 or later: with an older one LSFG 3.1
   * is prepared, and lsfg4 turns false.
   * Safe to run on a background thread before calling create(). */
  static bool prepare_cache(bool performance, bool &lsfg4, const char *dll_path,
                            const char *cache_root, std::string &out_directory,
                            std::string &error, bool (*cancelled)(void *) = nullptr,
                            void *cancel_ctx = nullptr);

  static std::unique_ptr<DrasticDekoLsfg> create(DkDevice device,
      unsigned width, unsigned height, bool performance, bool lsfg4, unsigned flow_denominator,
      const char *dll_path, const char *cache_root, std::string &error,
      unsigned generated_frames = 1, const char *prepared_directory = nullptr);
  ~DrasticDekoLsfg();

  const DkImage *input() const;
  unsigned capacity() const;
  bool set_direct_outputs(const DkImage *const *images, unsigned count);

  /* Multi-frame record with explicit scheduler timestamps (0..capacity()).
   * Stage 0 always runs so optical flow stays warm even when requested_count == 0
   * (native-rate passthrough). Direct swapchain output is used when
   * requested_count == 1 and direct_slot >= 0. */
  bool record_multi(DkCmdBuf cmd, const float *timestamps, unsigned requested_count,
                    const DkImage **generated_out, unsigned &generated_out_count,
                    const DkImage *&original, std::string &error,
                    int direct_slot = -1);

  /* Single-frame compatibility wrapper (midpoint timestamp 0.5). */
  bool record(DkCmdBuf cmd, const DkImage *&generated,
              const DkImage *&original, std::string &error,
              int direct_slot = -1);

  void reset();
private:
  struct State;
  explicit DrasticDekoLsfg(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};
