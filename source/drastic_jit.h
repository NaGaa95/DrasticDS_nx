#ifndef DRASTIC_JIT_H
#define DRASTIC_JIT_H

#include "so_util.h"

/* r2.6.0.4a stores its ARM7/ARM9 native code cache at BSS + 0x92000.
 * The three adjacent areas it marks RWX are 16 MiB, 1 MiB and 2 MiB. */
#define DRASTIC_JIT_OFFSET 0x001de000u
#define DRASTIC_JIT_SIZE   0x01300000u

/* Drastic encodes AArch64 PC-relative references while writing a block.  An
 * alias separated by a multiple of 8 GiB has identical low 33 address bits,
 * which preserves ADR/ADRP, literal-load and branch encodings. */
#define DRASTIC_JIT_ALIAS_CONGRUENCE UINT64_C(0x200000000)

int drastic_jit_install(so_module *mod);

#ifdef __SWITCH2__
/* Not for C: they take the place of single instructions. */
void drastic_jit_load_record(void);
void drastic_jit_find_record(void);
#else
void drastic_jit_primary_link_store(void);
void drastic_jit_nested_link_store(void);
#endif

#endif
