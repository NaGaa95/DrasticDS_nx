#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __SWITCH2__
/* There is no SaltyNX. */
static inline void saltynx_start(void) {}
static inline void saltynx_stop(void) {}
static inline void saltynx_set_resolution(uint32_t width, uint32_t height) { (void)width; (void)height; }
static inline void saltynx_frame(uint8_t api) { (void)api; }
static inline void saltynx_frame_count(uint8_t api, uint32_t count) { (void)api; (void)count; }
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
