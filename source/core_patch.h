#ifndef DRASTIC_NX_CORE_PATCH_H
#define DRASTIC_NX_CORE_PATCH_H

#include <stdbool.h>
#include <stdint.h>

#include "so_util.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Connects host functions to the loaded core (r2.6.0.4a build 109), between
 * so_resolve and so_finalize. Offsets are relative to the module. */
void core_patch_begin(so_module *module);
/* Makes the `bl target` at an offset call a host function instead. */
bool core_patch_call(uint32_t at, uint32_t target, void *function);
/* The same for the instruction `from`, in a function that has saved its return address. */
bool core_patch_insert_call(uint32_t at, uint32_t from, void *function);
/* Replaces a whole function, whose first instruction has to be `first`. */
bool core_patch_function(uint32_t at, uint32_t first, void *function);
bool core_patch_word(uint32_t at, uint32_t from, uint32_t to);
/* Where the core's own function will run. */
void *core_patch_address(uint32_t offset);

#ifdef __cplusplus
}
#endif

#endif
