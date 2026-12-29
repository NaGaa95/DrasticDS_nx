// SPDX-License-Identifier: GPL-3.0-or-later

#include "SwitchLSFG.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <lsfg/dll.hpp>
#include <switch.h>
#ifdef __SWITCH2__
#include "../nx2/nx2_platform.h"
#endif

extern "C" {
#include "../config.h"
#include "../drastic_renderer.h"
#include "../prefs.h"
}

struct LsfgSchedulerC {
  SwitchLSFGScheduler inner;
};

namespace {

std::atomic<bool> s_configured{false};
std::atomic<bool> s_prepared{false};
std::atomic<bool> s_installed{false};
std::atomic<bool> s_available{false};
std::atomic<bool> s_preparing{false};
std::atomic<bool> s_deko3d{false};
// -1: session default (follows prepared), 0/1: quick menu override.
std::atomic<int> s_session_override{-1};
std::atomic<bool> s_high_rate_passthrough{false};
std::atomic<bool> s_reset_session{false};
std::atomic<bool> s_in_game{true};
// Bit 0 is fast-forward; upper bits count transitions.
std::atomic<uint32_t> s_speed_control_state{0};

#ifdef __SWITCH2__
constexpr float kDefaultFlowScale = 0.5f;
constexpr int kHighestTarget = 120;
// "120 Hz docked mode"
std::atomic<bool> s_high_refresh{false};
#else
constexpr float kDefaultFlowScale = 0.25f;
constexpr int kHighestTarget = 60;
#endif
std::atomic<float> s_flow_scale{kDefaultFlowScale};
std::atomic<bool> s_performance{true};
std::atomic<bool> s_lsfg4{false};
std::atomic<uint8_t> s_mode{static_cast<uint8_t>(SwitchLSFGMode::Adaptive)};
std::atomic<uint32_t> s_multiplier{2};
std::atomic<uint32_t> s_target_fps{0};

// Open MAKO post-processing (independent of Lossless.dll / LSFGEnabled).
std::atomic<bool> s_mako_scaler{false};
std::atomic<uint32_t> s_mako_sharpness{50};
std::atomic<bool> s_mako_smaa{false};

float NormalizeFlowScale(float configured) {
  if (configured >= 0.75f) return 1.0f;
  return configured >= 0.375f ? 0.5f : 0.25f;
}

SwitchLSFGMode ParseMode(const char *mode_str) {
  if (mode_str && std::strcmp(mode_str, "fixed") == 0)
    return SwitchLSFGMode::Fixed;
  return SwitchLSFGMode::Adaptive;
}

bool FileReadable(const char *path) {
  if (!path || !*path) return false;
  std::FILE *file = std::fopen(path, "rb");
  if (!file) return false;
  std::fclose(file);
  return true;
}

bool IsEnabledInternal() {
  if (!s_prepared.load(std::memory_order_acquire))
    return false;
  const int ov = s_session_override.load(std::memory_order_acquire);
  return ov != 0;
}

} // namespace

const char *SwitchLSFG_DllPath(void) {
  return drastic_renderer_lsfg_dll_path();
}

const char *SwitchLSFG_VkPipelineCachePath(void) {
#ifdef __SWITCH2__
  return CACHE_DIR "/lsfg-vk-pipeline-cache-nx2.bin";
#else
  return CACHE_DIR "/lsfg-vk-pipeline-cache.bin";
#endif
}

const char *SwitchLSFG_DekoCacheRoot(void) {
  return "sdmc:" CACHE_DIR "/lsfg-deko3d";
}

void SwitchLSFG_ReloadRuntimeSettings(void) {
  // Open MAKO post-processing (always live, independent of Lossless.dll).
  s_mako_scaler.store(prefs_get_bool("Wrapper/MakoScaler", false),
                      std::memory_order_release);
  const int sharpness = prefs_get_int("Wrapper/MakoScalerSharpness", 50);
  s_mako_sharpness.store(static_cast<uint32_t>(std::clamp(sharpness, 0, 100)),
                         std::memory_order_release);
  s_mako_smaa.store(prefs_get_bool("Wrapper/MakoSMAA", false),
                    std::memory_order_release);

  s_flow_scale.store(
      NormalizeFlowScale(prefs_get_float("Wrapper/LSFGFlowScale", kDefaultFlowScale)),
      std::memory_order_release);
  s_lsfg4.store(prefs_get_int("Wrapper/LSFGModel", 3) == 4, std::memory_order_release);
  s_performance.store(prefs_get_bool("Wrapper/LSFGPerformance", true),
                      std::memory_order_release);
  const SwitchLSFGMode mode =
      ParseMode(prefs_get_string("Wrapper/LSFGMode", "adaptive"));
  s_mode.store(static_cast<uint8_t>(mode), std::memory_order_release);

  const int mult = prefs_get_int("Wrapper/LSFGMultiplier", 2);
  s_multiplier.store(static_cast<uint32_t>(std::clamp(mult, 2, 4)),
                     std::memory_order_release);

  const int target = prefs_get_int("Wrapper/LSFGTargetFps", 0);
  const uint32_t clamped_target =
      target <= 0 ? 0u : static_cast<uint32_t>(std::clamp(target, 40, kHighestTarget));
  s_target_fps.store(clamped_target, std::memory_order_release);
#ifdef __SWITCH2__
  s_high_refresh.store(prefs_get_bool("Wrapper/LSFG120Hz", false),
                       std::memory_order_release);
#endif
}

void SwitchLSFG_Configure(bool deko3d) {
  SwitchLSFG_ReloadRuntimeSettings();

  const bool requested = prefs_get_bool("Wrapper/LSFGEnabled", false);
  const bool installed = FileReadable(SwitchLSFG_DllPath());
  const bool prepared = requested && installed;

  s_installed.store(installed, std::memory_order_release);
  s_deko3d.store(deko3d, std::memory_order_release);
  s_prepared.store(prepared, std::memory_order_release);
  // When enabled in launcher, start active on Deko3D and Vulkan (toggleable in Quick Menu).
  s_session_override.store(prepared ? 1 : 0, std::memory_order_release);
  s_available.store(deko3d && prepared, std::memory_order_release);
  s_preparing.store(false, std::memory_order_release);
  s_high_rate_passthrough.store(false, std::memory_order_release);
  s_reset_session.store(false, std::memory_order_release);
  s_in_game.store(true, std::memory_order_release);
  s_speed_control_state.store(0, std::memory_order_release);
  s_configured.store(true, std::memory_order_release);
}

bool SwitchLSFG_IsConfigured(void) {
  return s_configured.load(std::memory_order_acquire);
}

void SwitchLSFG_SetGameState(bool in_game, bool fast_forward) {
  const bool prev_in_game =
      s_in_game.exchange(in_game, std::memory_order_acq_rel);
  if (prev_in_game != in_game)
    s_reset_session.store(true, std::memory_order_release);

  uint32_t cur = s_speed_control_state.load(std::memory_order_acquire);
  for (;;) {
    const bool prev_ff = (cur & 1u) != 0;
    if (prev_ff == fast_forward)
      break;
    const uint32_t next = ((cur & ~1u) + 2u) | (fast_forward ? 1u : 0u);
    if (s_speed_control_state.compare_exchange_weak(cur, next,
                                                    std::memory_order_acq_rel))
      break;
  }
}

void SwitchLSFG_SetStatus(bool available, bool high_rate, bool preparing) {
  s_available.store(available, std::memory_order_release);
  s_high_rate_passthrough.store(high_rate, std::memory_order_release);
  s_preparing.store(preparing, std::memory_order_release);
}

bool SwitchLSFG_IsPrepared(void) {
  return s_prepared.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsInstalled(void) {
  return s_installed.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsAvailable(void) {
  return s_available.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsPreparing(void) {
  return s_preparing.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsEnabled(void) {
  return IsEnabledInternal();
}

bool SwitchLSFG_IsHighRatePassthrough(void) {
  return s_high_rate_passthrough.load(std::memory_order_acquire);
}

bool SwitchLSFG_WantsFp16(void) {
  return false;
}

int SwitchLSFG_GetMode(void) {
  return static_cast<int>(s_mode.load(std::memory_order_acquire));
}

uint32_t SwitchLSFG_GetMultiplier(void) {
  return s_multiplier.load(std::memory_order_acquire);
}

uint32_t SwitchLSFG_GetTargetFps(void) {
  return s_target_fps.load(std::memory_order_acquire);
}

float SwitchLSFG_GetFlowScale(void) {
  return s_flow_scale.load(std::memory_order_acquire);
}

bool SwitchLSFG_GetLsfg4(void) {
  return s_lsfg4.load(std::memory_order_acquire);
}

bool SwitchLSFG_RunsLsfg4(void) {
  // (a DLL that still has half precision is older than LSFG 4)
  static const bool old_dll = lsfg::dll_has_half_precision(SwitchLSFG_DllPath());
  return SwitchLSFG_GetLsfg4() && !old_dll;
}

bool SwitchLSFG_GetPerformance(void) {
  return s_performance.load(std::memory_order_acquire);
}

bool SwitchLSFG_GetMakoScaler(void) {
  return s_mako_scaler.load(std::memory_order_acquire);
}

uint32_t SwitchLSFG_GetMakoSharpness(void) {
  return s_mako_sharpness.load(std::memory_order_acquire);
}

bool SwitchLSFG_GetMakoSMAA(void) {
  return s_mako_smaa.load(std::memory_order_acquire);
}

uint32_t SwitchLSFG_DisplayRefreshHz(void) {
#ifdef __SWITCH2__
  return static_cast<uint32_t>(nx2DisplayRefreshRate());
#else
  return 60u;
#endif
}

void SwitchLSFG_FollowSource(bool active, float source_fps) {
#ifdef __SWITCH2__
  // From the first 50/60 FPS measurement until frame generation is turned off.
  static bool requested = false;
  if (!SwitchLSFG_IsEnabled() || !s_high_refresh.load(std::memory_order_acquire))
    requested = false;
  else if (active && source_fps >= 44.0f)
    requested = true;
  if (nx2DisplaySetFrameGeneration(requested))
    nx2DisplayReapply();
#else
  (void)active;
  (void)source_fps;
#endif
}

void SwitchLSFG_RequestEnabled(bool enabled) {
  if (!s_prepared.load(std::memory_order_acquire))
    return;
  s_session_override.store(enabled ? 1 : 0, std::memory_order_release);
  s_reset_session.store(true, std::memory_order_release);
}

void SwitchLSFG_ResetSession(void) {
  s_reset_session.store(true, std::memory_order_release);
}

SwitchLSFGState SwitchLSFG_PollState() {
  SwitchLSFGState out{};
  out.enabled = IsEnabledInternal();
  const uint32_t speed_state =
      s_speed_control_state.load(std::memory_order_acquire);
  out.speed_control_state = speed_state;
  const bool in_game = s_in_game.load(std::memory_order_acquire);
  const bool fast_forward = (speed_state & 1u) != 0;
  out.active = out.enabled && in_game && !fast_forward;
  out.reset_session = s_reset_session.exchange(false, std::memory_order_acq_rel);
  out.flow_scale = s_flow_scale.load(std::memory_order_acquire);
  out.performance = s_performance.load(std::memory_order_acquire);
  out.lsfg4 = s_lsfg4.load(std::memory_order_acquire);
  out.mode = static_cast<SwitchLSFGMode>(s_mode.load(std::memory_order_acquire));
  out.multiplier = s_multiplier.load(std::memory_order_acquire);
  out.target_fps = s_target_fps.load(std::memory_order_acquire);
  out.fp16 = false;
  return out;
}

SwitchMakoPostConfig SwitchLSFG_GetMakoPostConfig() {
  SwitchMakoPostConfig cfg{};
  cfg.scaler_enabled = s_mako_scaler.load(std::memory_order_acquire);
  cfg.scaler_sharpness = s_mako_sharpness.load(std::memory_order_acquire);
  cfg.smaa_enabled = s_mako_smaa.load(std::memory_order_acquire);
  return cfg;
}

void SwitchLSFG_PollStateC(LsfgStateC *out) {
  if (!out) return;
  const SwitchLSFGState st = SwitchLSFG_PollState();
  out->enabled = st.enabled;
  out->active = st.active;
  out->reset_session = st.reset_session;
  out->speed_control_state = st.speed_control_state;
  out->flow_scale = st.flow_scale;
  out->performance = st.performance;
  out->lsfg4 = st.lsfg4;
  out->mode = static_cast<int>(st.mode);
  out->multiplier = st.multiplier;
  out->target_fps = st.target_fps;
  out->fp16 = st.fp16;
}

LsfgSchedulerC *SwitchLSFG_SchedulerCreate(void) {
  return new LsfgSchedulerC();
}

void SwitchLSFG_SchedulerDestroy(LsfgSchedulerC *sched) {
  delete sched;
}

void SwitchLSFG_SchedulerReset(LsfgSchedulerC *sched) {
  if (sched) sched->inner.Reset();
}

void SwitchLSFG_SchedulerConfigure(LsfgSchedulerC *sched, int mode,
                                   uint32_t multiplier, uint32_t target_fps,
                                   uint32_t display_refresh_hz) {
  if (!sched) return;
  SwitchLSFGSchedulerConfig cfg;
  cfg.mode = static_cast<SwitchLSFGMode>(mode);
  cfg.multiplier = multiplier;
  cfg.targetFps = target_fps;
  cfg.displayRefreshHz = display_refresh_hz;
  sched->inner.Configure(cfg);
}

void SwitchLSFG_SchedulerEvaluate(LsfgSchedulerC *sched, double now_sec,
                                  bool active, bool new_real_frame,
                                  uint32_t speed_control_state,
                                  bool reset_session, LsfgFramePlanC *out) {
  if (!out) return;
  *out = {};
  if (!sched) return;
  const SwitchLSFGFramePlan plan = sched->inner.Evaluate(
      now_sec, active, new_real_frame, speed_control_state, reset_session);
  out->count = plan.count;
  for (uint32_t i = 0; i < 3; ++i)
    out->timestamps[i] = plan.timestamps[i];
  out->reset_history = plan.resetHistory;
  out->high_rate_passthrough = plan.highRatePassthrough;
  out->update_history = plan.updateHistory;
  out->effective_target_hz = plan.effectiveTargetHz;
  out->smoothed_source_fps = plan.smoothedSourceFps;
  out->raw_interval_ms = plan.rawIntervalMs;
  out->reset_reason = plan.resetReason;
}

uint32_t SwitchLSFG_RequiredGeneratedCapacity(int mode, uint32_t multiplier,
                                              uint32_t display_refresh_hz) {
  SwitchLSFGSchedulerConfig cfg;
  cfg.mode = static_cast<SwitchLSFGMode>(mode);
  cfg.multiplier = multiplier;
  cfg.displayRefreshHz = display_refresh_hz;
  return SwitchLSFGScheduler::RequiredGeneratedCapacity(cfg);
}
