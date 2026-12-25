/* util.c -- misc utility functions
 *
 * Copyright (C) 2021 fgsfds, Andy Nguyen
 *
 * This software may be modified and distributed under the terms
 * of the MIT license.  See the LICENSE file for details.
 */

#include <switch.h>

#include "util.h"

void cpu_boost(int on) {
  appletSetCpuBoostMode(on ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal);
}

void *find_large_aligned(void *(*find)(size_t size, size_t guard_size), size_t size, size_t guard_size) {
  const uintptr_t found = size >= LARGE_PAGE ? (uintptr_t)find(size + LARGE_PAGE, guard_size) : 0;
  return found ? (void *)((found + LARGE_PAGE - 1) & ~(uintptr_t)(LARGE_PAGE - 1)) : find(size, guard_size);
}

int ret0(void) { return 0; }
