#pragma once

#include <stdint.h>
#ifdef __SWITCH2__
#include "nx2_fps.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __SWITCH2__
/* Without SaltyNX, overlays read these from the program's memory (nx2_fps.h). */
static inline void saltynx_start(void) {}
static inline void saltynx_stop(void) { nx2FpsStop(); }
static inline void saltynx_set_resolution(uint32_t width, uint32_t height) { nx2FpsSetResolution(width, height, width, height); }
static inline void saltynx_frame(uint8_t api) { (void)api; nx2FpsFrame(1); }
static inline void saltynx_frame_count(uint8_t api, uint32_t count) { (void)api; nx2FpsFrame(count); }
#else
void saltynx_start(void);
void saltynx_stop(void);
void saltynx_set_resolution(uint32_t width, uint32_t height);
void saltynx_frame(uint8_t api);
void saltynx_frame_count(uint8_t api, uint32_t count);
#endif

#ifdef __cplusplus
}
#endif
