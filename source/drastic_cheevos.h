#ifndef DRASTIC_NX_CHEEVOS_H
#define DRASTIC_NX_CHEEVOS_H

#include <stdbool.h>

#include "drastic_config.h"

/* RetroAchievements, in Casual mode only: the port has savestates and cheats.
 * Everything does nothing while it is turned off or not signed in. */

/* Before the emulation thread starts. Signs in and loads the game's
 * achievements on a thread of its own. */
void drastic_cheevos_init(const DrasticRuntimeConfig *config,
                          const char *rom_path);
/* After the emulation thread has ended. Waits a few seconds for an unlock
 * that is still being sent. */
void drastic_cheevos_shutdown(void);

/* Main RAM (4 MiB) and the ARM9's data TCM (16 KiB), or NULL for what is not
 * known. Any thread, at any time. Nothing is evaluated without main RAM. */
void drastic_cheevos_set_memory(const void *main_ram, const void *dtcm);

/* The emulation thread, exactly once per emulated frame (fast-forward
 * included), always at the same point of the frame. */
void drastic_cheevos_frame(void);
/* The main loop, while the emulation is paused. */
void drastic_cheevos_idle(void);

/* Right after the core was asked. It resets and loads when it runs the next
 * frame, so both take effect here one frame later. */
void drastic_cheevos_reset(void);
void drastic_cheevos_state_loaded(int slot);
/* Once the state's file is written and before the emulation goes on. */
void drastic_cheevos_state_saved(int slot);

/* What to draw over the game, for overlay_draw_hud(). 0: nothing. */
unsigned drastic_cheevos_popup_version(void);
void drastic_cheevos_draw_popups(void);

typedef struct {
  char title[128];
  char description[256];
  char progress[24];
  unsigned points;
  bool unlocked;
} DrasticCheevo;

typedef struct {
  char player[64];
  unsigned player_points;
  unsigned unlocked;
  unsigned points;
  unsigned points_unlocked;
  int count;
  DrasticCheevo cheevos[];
} DrasticCheevoList;

/* The game was identified and its achievements are loaded. */
bool drastic_cheevos_available(void);
/* free() it. */
DrasticCheevoList *drastic_cheevos_list(void);

#endif
