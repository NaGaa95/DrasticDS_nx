/* util.h -- misc utility functions
 *
 * Copyright (C) 2021 fgsfds, Andy Nguyen
 *
 * This software may be modified and distributed under the terms
 * of the MIT license.  See the LICENSE file for details.
 */

#ifndef __UTIL_H__
#define __UTIL_H__

#include <stddef.h>

#define LARGE_PAGE 0x200000

void cpu_boost(int on);

// Address space for memory that is aligned to a large page: the kernel maps it with large pages where both are, and
// the CPU keeps far more of it in its TLB. The caller holds virtmemLock().
void *find_large_aligned(void *(*find)(size_t size, size_t guard_size), size_t size, size_t guard_size);

int ret0(void);

static inline void* armGetTlsRw(void) {
  void* ret;
  __asm__ ("mrs %x[data], s3_3_c13_c0_2" : [data] "=r" (ret));
  return ret;
}

static inline void armSetTlsRw(void *addr) {
  __asm__  ("msr s3_3_c13_c0_2, %0" : : "r"(addr));
}

#endif
