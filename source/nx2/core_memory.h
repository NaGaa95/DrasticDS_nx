/* The core's code and memory on the Switch 2, where a program can neither map
 * code itself nor map memory twice. */
#ifndef DRASTIC_CORE_MEMORY_H
#define DRASTIC_CORE_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../so_util.h"

/* Chooses where the module will run. */
bool core_memory_reserve(so_module *module);
/* Patches the module, after core_patch_begin. */
bool core_memory_install(void);

/* The recompiler writes its code to a copy of its area. */
uint8_t *core_code_writable(const void *code);
/* Notes a range of the copy that has to become executable. */
void core_code_changed(const void *writable, size_t size);
bool core_code_publish(void);
/* Replaces the core's functions that look up translated code (core_blocks.c). */
bool core_blocks_install(void);

/* Tells the 2D engines about a change of video memory while they draw. */
void core_video_memory_changed(const void *start, size_t size);

#endif
