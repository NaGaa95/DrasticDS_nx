#ifndef DRASTIC_NX_GAME_FIXES_H
#define DRASTIC_NX_GAME_FIXES_H

#include <stdbool.h>

#include "so_util.h"

/* Errors of the core's video that show in games. After core_patch_begin(). */
bool drastic_game_fixes_install(so_module *module);

#endif
