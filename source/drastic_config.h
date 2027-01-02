#ifndef DRASTIC_NX_RUNTIME_CONFIG_H
#define DRASTIC_NX_RUNTIME_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

#include "drastic_custom_shader.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRASTIC_GPU3D_SCALE_LIMIT 6

typedef enum {
  DRASTIC_LAYOUT_VERTICAL,
  DRASTIC_LAYOUT_HORIZONTAL,
  DRASTIC_LAYOUT_TOP_ONLY,
  DRASTIC_LAYOUT_BOTTOM_ONLY,
  DRASTIC_LAYOUT_HYBRID_TOP,
  DRASTIC_LAYOUT_HYBRID_BOTTOM,
  DRASTIC_LAYOUT_CUSTOM,
} DrasticLayoutMode;

typedef enum {
  DRASTIC_FILTER_NEAREST,
  DRASTIC_FILTER_LINEAR,
  DRASTIC_FILTER_QUILEZ,
  DRASTIC_FILTER_SCANLINE,
  DRASTIC_FILTER_SCALE2X,
  DRASTIC_FILTER_HQ2X,
  DRASTIC_FILTER_FXAA,
  DRASTIC_FILTER_FXAA_HQ,
  DRASTIC_FILTER_SMAA,
  DRASTIC_FILTER_CUSTOM,
  DRASTIC_FILTER_COUNT,
} DrasticVideoFilter;

typedef enum {
  DRASTIC_MICROPHONE_SIMULATED,
  DRASTIC_MICROPHONE_EXTERNAL,
} DrasticMicrophoneSource;

typedef enum {
  DRASTIC_STYLUS_OFF,
  DRASTIC_STYLUS_STICK,
  DRASTIC_STYLUS_MOTION,
} DrasticStylusMode;

/* What the right stick's directions belong to when the picture is rotated. */
typedef enum {
  DRASTIC_STICK_CURSOR_AUTO,
  DRASTIC_STICK_CURSOR_GAME,
  DRASTIC_STICK_CURSOR_SCREEN,
} DrasticStickCursor;

typedef struct {
  float x;
  float y;
  float width;
  float height;
  int screen;       /* 0 = DS top, 1 = DS bottom */
  int touch_target; /* accepts touchscreen input */
} DrasticScreenRect;

typedef struct {
  char rom_path[1024];
  char core_path[256];
  char launcher_path[1024];
  char firmware_nickname[32];
  DrasticLayoutMode layout;
  int swap_screens;
  int rotation;
  int screen_gap;
  int integer_scale;
  int custom_aspect_lock;
  int low_latency;
  int gpu3d_scale; /* 0: DraStic draws the 3D */
  DrasticVideoFilter video_filter;
  char custom_shader[DRASTIC_CUSTOM_SHADER_PATH_MAX];
  char background[1024];
  char background_cache[1024];
  int background_fit; /* 0 = contain, 1 = fill, 2 = stretch */
  int ambient_background;
  int show_fps;
  int volume;
  int microphone_enabled;
  DrasticMicrophoneSource microphone_source;
  int autosave_seconds;
  int vibration;
  int motion;
  int lua_enabled;
  int achievements;
  int achievement_popups;
  int achievement_indicators;
  int achievement_leaderboards;
  int achievement_encore;
  DrasticStylusMode stylus_mode;
  DrasticStickCursor stick_cursor;
  int mouse_stylus;
  int motion_stylus_sensitivity;
  int stylus_x;
  int stylus_y;
  int stylus_visible;
  int screen_count;
  uint32_t firmware_userdata;
  uint64_t core_config;
  DrasticScreenRect screens[3];
  /* Normalized custom rectangles. Index 0 is the DS top screen. */
  DrasticScreenRect custom_screens[2];
} DrasticRuntimeConfig;

void drastic_config_load(DrasticRuntimeConfig *config);
uint64_t drastic_config_build_core_config(void);
uint64_t drastic_config_for_fast_forward(uint64_t config);
const char *drastic_config_filter_name(DrasticVideoFilter filter);
void drastic_config_calculate_layout(DrasticRuntimeConfig *config,
                                     int width, int height);
/* The ambient background has this many colours a side, which follow the
 * pictures of the game by this much each. */
#define DRASTIC_AMBIENT_SIZE 16
#define DRASTIC_AMBIENT_WEIGHT 0.06f
/* The screen it follows, or -1 without it. */
int drastic_config_ambient_screen(const DrasticRuntimeConfig *config);
bool drastic_config_map_touch(const DrasticRuntimeConfig *config,
                              float panel_x, float panel_y,
                              int *ds_x, int *ds_y);
bool drastic_config_map_touch_rects(const DrasticScreenRect *screens,
                                    int screen_count, int rotation,
                                    float panel_x, float panel_y,
                                    int *ds_x, int *ds_y);
bool drastic_config_map_stylus(const DrasticRuntimeConfig *config,
                               int ds_x, int ds_y,
                               float *panel_x, float *panel_y);

#ifdef __cplusplus
}
#endif

#endif
