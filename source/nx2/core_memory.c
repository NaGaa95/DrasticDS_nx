#ifdef __SWITCH2__

#include "core_memory.h"

#include <errno.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <kaihen.h>
#include <switch.h>

#include "../core_patch.h"
#include "../drastic_jit.h"
#include "../error.h"
#include "../libc_shim.h"
#include "../util.h"

#define PAGE 0x1000u
#define PROT_EXEC 4
#define MAP_FAILED ((void *)-1)

/* ---- code ---- */

/* kaiHEN maps code for a program (libkaihen). */
Result __nx_jit_map_code(void *destination, void *source, size_t size);
Result __nx_jit_unmap_code(void *destination, void *source, size_t size);

/* Generated code reaches the core with branches of 26 bits, so its copy has to
 * be a multiple of their span away. */
#define BRANCH_SPAN 0x10000000u
#define GUARD 0x4000u

typedef struct {
  uint8_t *destination, *source;
  size_t size;
  bool code;
} Mapping;

static Mapping g_mappings[8];
static unsigned g_mapping_count;
static uint8_t *g_writable; /* where the module would start for the copy */
static Jit g_jit;

#define MAX_CHANGES 64
static _Thread_local KaihenJitRange g_changes[MAX_CHANGES];
static _Thread_local unsigned g_change_count;

/* Only the stack region can have the core's data next to its code. */
static uintptr_t find_place(uintptr_t like, size_t size) {
  u64 start = 0, length = 0;
  if (R_FAILED(svcGetInfo(&start, InfoType_StackRegionAddress, CUR_PROCESS_HANDLE, 0)) ||
      R_FAILED(svcGetInfo(&length, InfoType_StackRegionSize, CUR_PROCESS_HANDLE, 0)))
    return 0;
  for (u64 at = start + GUARD + ((like - start - GUARD) & (BRANCH_SPAN - 1)); at + size + GUARD <= start + length;
       at += BRANCH_SPAN) {
    MemoryInfo info;
    u32 page;
    if (R_FAILED(svcQueryMemory(&info, &page, at - GUARD))) return 0;
    if (info.type == MemType_Unmapped && info.addr + info.size >= at + size + GUARD) return at;
  }
  return 0;
}

bool core_memory_reserve(so_module *module) {
  g_writable = memalign(LARGE_PAGE, DRASTIC_JIT_OFFSET + DRASTIC_JIT_SIZE);
  if (!g_writable) return false;
  virtmemLock();
  module->load_virtbase = (void *)find_place((uintptr_t)g_writable, module->load_size);
  module->load_memrv = module->load_virtbase ? virtmemAddReservation(module->load_virtbase, module->load_size) : NULL;
  virtmemUnlock();
  return module->load_memrv != NULL;
}

static Result map(const so_module *module, size_t offset, size_t size, bool code) {
  Mapping mapping = {
      .destination = (uint8_t *)module->load_virtbase + offset,
      .source = (uint8_t *)module->load_base + offset,
      .size = size,
      .code = code,
  };
  if (g_mapping_count == sizeof(g_mappings) / sizeof(*g_mappings))
    return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
  const Result rc = code ? __nx_jit_map_code(mapping.destination, mapping.source, size)
                         : svcMapMemory(mapping.destination, mapping.source, size);
  if (R_SUCCEEDED(rc)) g_mappings[g_mapping_count++] = mapping;
  return rc;
}

void so_finalize(so_module *module) {
  size_t text_size = 0;
  for (int i = 0; i < module->phnum; i++) {
    const Elf64_Phdr *segment = &module->phdr[i];
    if (segment->p_type == PT_LOAD && (segment->p_flags & PF_X))
      text_size = ALIGN_MEM(segment->p_vaddr + segment->p_memsz, PAGE);
  }
  const size_t code_end = DRASTIC_JIT_OFFSET + DRASTIC_JIT_SIZE;
  if (!text_size || text_size > DRASTIC_JIT_OFFSET || code_end > module->load_size)
    fatal_error("Unsupported Drastic ARM64 core JIT layout.");

  uint8_t *writable = g_writable + DRASTIC_JIT_OFFSET;
  memcpy(writable, (uint8_t *)module->load_base + DRASTIC_JIT_OFFSET, DRASTIC_JIT_SIZE);
  armDCacheFlush(module->load_base, module->load_size);
  Result rc = map(module, 0, text_size, true);
  if (R_SUCCEEDED(rc)) rc = map(module, text_size, DRASTIC_JIT_OFFSET - text_size, false);
  if (R_SUCCEEDED(rc)) rc = map(module, DRASTIC_JIT_OFFSET, DRASTIC_JIT_SIZE, true);
  if (R_SUCCEEDED(rc)) {
    const Mapping *mapping = &g_mappings[g_mapping_count - 1];
    g_jit = (Jit){
        .type = JitType_SetProcessMemoryPermission,
        .size = mapping->size,
        .src_addr = mapping->source,
        .rx_addr = mapping->destination,
        .rw_addr = writable,
        .is_executable = true,
    };
    KaihenJitAliasInfo info = {0};
    rc = kaihenMapJitAlias(&g_jit, &info);
  }
  if (R_SUCCEEDED(rc)) rc = map(module, code_end, module->load_size - code_end, false);
  if (R_FAILED(rc)) fatal_error("Could not map the Drastic core:\n%08x", rc);
}

uint32_t so_unload(so_module *module) {
  while (g_mapping_count) {
    const Mapping *mapping = &g_mappings[g_mapping_count - 1];
    const Result rc = mapping->code ? __nx_jit_unmap_code(mapping->destination, mapping->source, mapping->size)
                                    : svcUnmapMemory(mapping->destination, mapping->source, mapping->size);
    if (R_FAILED(rc)) return rc;
    g_mapping_count--;
  }
  virtmemLock();
  virtmemRemoveReservation(module->load_memrv);
  virtmemUnlock();
  memset(&g_jit, 0, sizeof(g_jit));
  free(g_writable);
  g_writable = NULL;
  memset(module, 0, sizeof(*module));
  return 0;
}

uint8_t *core_code_writable(const void *code) {
  return (uint8_t *)g_jit.rw_addr + ((const uint8_t *)code - (const uint8_t *)g_jit.rx_addr);
}

static int compare_ranges(const void *a, const void *b) {
  const KaihenJitRange *x = a, *y = b;
  return x->offset < y->offset ? -1 : x->offset > y->offset;
}

bool core_code_publish(void) {
  if (!g_change_count) return true;
  qsort(g_changes, g_change_count, sizeof(*g_changes), compare_ranges);
  unsigned last = 0;
  for (unsigned i = 1; i < g_change_count; i++) {
    KaihenJitRange *range = &g_changes[last];
    const u64 end = g_changes[i].offset + g_changes[i].size;
    if (g_changes[i].offset > range->offset + range->size)
      g_changes[++last] = g_changes[i];
    else if (end > range->offset + range->size)
      range->size = end - range->offset;
  }
  g_change_count = 0;
  return R_SUCCEEDED(kaihenJitPublishRanges(&g_jit, g_changes, last + 1));
}

void core_code_changed(const void *writable, size_t size) {
  if (!size) return;
  if (g_change_count == MAX_CHANGES) core_code_publish();
  g_changes[g_change_count++] = (KaihenJitRange){
      .offset = (u64)((const uint8_t *)writable - (const uint8_t *)g_jit.rw_addr),
      .size = size,
  };
}

int jit_redirect_translate(uintptr_t address, size_t size, uintptr_t *redirected) {
  const uintptr_t start = (uintptr_t)g_jit.rx_addr;
  if (!start || address < start || address - start >= g_jit.size || size > g_jit.size - (address - start)) return 0;
  *redirected = (uintptr_t)core_code_writable((const void *)address);
  return 1;
}

void jit_redirect_sync(uintptr_t address, size_t size) {
  core_code_changed(core_code_writable((const void *)address), size);
  core_code_publish();
}

/* ---- memory ---- */

/* The core has the DS's memory in two shared regions and maps each a second
 * time, with parts of it in other places:
 * - The main memory as the ARM9 sees it, a shortcut for its loads. Its
 *   addresses stay without memory, and generated code goes the other way.
 * - Video memory as the 2D engines see it. That is a copy here, renewed before
 *   they draw. */
#define REGION_FD 0x40000000
#define VIDEO_PAGE 0x4000u
#define VIDEO_PAGES 512u
#define VIDEO_UNMAPPED 0xa4000u /* the page of zeros */

typedef struct {
  uint8_t *data;
  size_t size;
  bool mapped;
  uint8_t *window;
  size_t window_size;
  VirtmemReservation *reservation; /* the window has no memory */
} Region;

static Region g_regions[4];
static uint32_t g_video_offset[VIDEO_PAGES]; /* 1 + the offset, or 0 */
static Region *g_video;

static void (*g_draw_lines)(uint8_t *gpu, uint32_t line);

static Region *region_of(int fd) {
  const unsigned index = (unsigned)(fd - REGION_FD);
  return index < sizeof(g_regions) / sizeof(*g_regions) && g_regions[index].data ? &g_regions[index] : NULL;
}

int ASharedMemory_create_fake(const char *name, size_t size) {
  (void)name;
  size = ALIGN_MEM(size, (size_t)PAGE);
  for (unsigned i = 0; i < sizeof(g_regions) / sizeof(*g_regions); i++) {
    Region *region = &g_regions[i];
    if (region->data) continue;
    region->data = memalign(size >= LARGE_PAGE ? LARGE_PAGE : PAGE, size);
    if (!region->data) break;
    memset(region->data, 0, size);
    region->size = size;
    return REGION_FD + (int)i;
  }
  errno = ENOMEM;
  return -1;
}

/* A mapping outlives its descriptor. */
int close_fake(int fd) {
  Region *region = region_of(fd);
  if (!region) return close(fd);
  if (!region->mapped) {
    free(region->data);
    memset(region, 0, sizeof(*region));
  }
  return 0;
}

int ashmem_ioctl(int fd, unsigned long request, int *result) {
  const Region *region = region_of(fd);
  if (!region) return -1;
  switch (request & 0xffffffffu) {
    case 0x7704: *result = (int)region->size; break; /* ASHMEM_GET_SIZE */
    case 0x7706: *result = 7; break;                 /* ASHMEM_GET_PROT_MASK */
    default: *result = 0; break;
  }
  return 0;
}

static void *map_window(Region *region, size_t size) {
  if (region->window) return MAP_FAILED;
  if (size == VIDEO_PAGES * VIDEO_PAGE) {
    region->window = memalign(LARGE_PAGE, size);
    if (!region->window) return MAP_FAILED;
    memset(region->window, 0, size);
    memset(g_video_offset, 0, sizeof(g_video_offset));
    g_video = region;
  } else {
    virtmemLock();
    region->window = virtmemFindAslr(size, PAGE);
    region->reservation = region->window ? virtmemAddReservation(region->window, size) : NULL;
    virtmemUnlock();
    if (!region->reservation) {
      region->window = NULL;
      return MAP_FAILED;
    }
  }
  region->window_size = size;
  return region->window;
}

static bool in_window(const Region *region, const void *address, size_t size) {
  const size_t offset = (size_t)((const uint8_t *)address - region->window);
  return region->window && offset < region->window_size && size <= region->window_size - offset;
}

static void copy_video_page(unsigned page) {
  memcpy(g_video->window + page * VIDEO_PAGE, g_video->data + g_video_offset[page] - 1, VIDEO_PAGE);
}

static void *map_region(Region *region, void *address, size_t size, off_t offset) {
  if (offset < 0 || (size_t)offset > region->size || size > region->size - (size_t)offset) {
    errno = EINVAL;
    return MAP_FAILED;
  }
  if (!address) {
    if (region->mapped) return map_window(region, size);
    region->mapped = true;
    return region->data + offset;
  }
  if (!in_window(region, address, size)) {
    errno = EINVAL;
    return MAP_FAILED;
  }
  if (region == g_video) {
    const unsigned first = (unsigned)((uint8_t *)address - region->window) / VIDEO_PAGE;
    for (unsigned i = 0; i < size / VIDEO_PAGE; i++) {
      g_video_offset[first + i] = 1 + (uint32_t)offset + i * VIDEO_PAGE;
      copy_video_page(first + i);
    }
  }
  return address;
}

/* The core maps the game's file to read it. */
static void *map_file(size_t length, size_t size, int prot, int fd, off_t offset) {
  uint8_t *data = prot & PROT_EXEC ? NULL : memalign(PAGE, size);
  const off_t position = lseek(fd, 0, SEEK_CUR);
  if (!data || position < 0 || lseek(fd, offset, SEEK_SET) < 0) {
    free(data);
    errno = ENOMEM;
    return MAP_FAILED;
  }
  size_t done = 0;
  ssize_t count = 1;
  while (done < length && count > 0) {
    const size_t rest = length - done;
    count = read(fd, data + done, rest < 1024 * 1024 ? rest : 1024 * 1024);
    if (count > 0) done += (size_t)count;
  }
  memset(data + done, 0, size - done);
  if (count < 0 || lseek(fd, position, SEEK_SET) < 0) {
    free(data);
    errno = EIO;
    return MAP_FAILED;
  }
  return data;
}

void *mmap_fake(void *address, size_t length, int prot, int flags, int fd, off_t offset) {
  (void)flags;
  const size_t size = ALIGN_MEM(length, (size_t)PAGE);
  if (!size) return MAP_FAILED;
  Region *region = region_of(fd);
  if (region) return map_region(region, address, size, offset);
  if (fd >= 0) return map_file(length, size, prot, fd, offset);
  void *data = prot & PROT_EXEC ? NULL : memalign(PAGE, size);
  if (!data) {
    errno = ENOMEM;
    return MAP_FAILED;
  }
  memset(data, 0, size);
  return data;
}

int mprotect_fake(void *address, size_t length, int prot) {
  (void)address;
  (void)length;
  (void)prot;
  return 0;
}

static void free_window(Region *region) {
  if (region->reservation) {
    virtmemLock();
    virtmemRemoveReservation(region->reservation);
    virtmemUnlock();
  } else {
    free(region->window);
  }
  if (region == g_video) g_video = NULL;
  region->reservation = NULL;
  region->window = NULL;
  region->window_size = 0;
}

static void free_region(Region *region) {
  free_window(region);
  free(region->data);
  memset(region, 0, sizeof(*region));
}

int munmap_fake(void *address, size_t length) {
  for (unsigned i = 0; i < sizeof(g_regions) / sizeof(*g_regions); i++) {
    Region *region = &g_regions[i];
    if (!region->data) continue;
    /* The places in a window are freed to map something else there. */
    if (in_window(region, address, 1)) {
      if (length >= region->window_size) free_window(region);
      return 0;
    }
    if ((uint8_t *)address >= region->data && (uint8_t *)address < region->data + region->size) return 0;
  }
  free(address);
  return 0;
}

void libc_memory_shutdown(void) {
  for (unsigned i = 0; i < sizeof(g_regions) / sizeof(*g_regions); i++)
    if (g_regions[i].data) free_region(&g_regions[i]);
}

int sigaction_fake(int signal, const void *action, void *old_action) {
  (void)signal;
  (void)action;
  (void)old_action;
  return 0;
}

void core_video_memory_changed(const void *start, size_t size) {
  if (!g_video) return;
  const size_t offset = (size_t)((const uint8_t *)start - g_video->data);
  if (offset >= g_video->size) return;
  for (unsigned page = 0; page < VIDEO_PAGES; page++)
    if (g_video_offset[page] && offset / VIDEO_PAGE == (g_video_offset[page] - 1) / VIDEO_PAGE)
      memcpy(g_video->window + page * VIDEO_PAGE + offset % VIDEO_PAGE, start, size);
}

/* r2.6.0.4a build 109. */
enum {
  DRAW_LINES = 0x3cd78,   /* the 2D engines up to a line, after it has mapped their memory */
  LINES_DRAWN = 0x458854, /* in the GPU, u16 */
  LAST_LINE = 191,
};

static const uint32_t draw_lines_calls[] = {0x2d074, 0x2d0b0, 0x2d0f8, 0x2d140, 0x2d188, 0x3cfe4};

static void draw_lines(uint8_t *gpu, uint32_t line) {
  uint16_t drawn;
  memcpy(&drawn, gpu + LINES_DRAWN, sizeof(drawn));
  if (g_video && drawn <= LAST_LINE && line >= drawn)
    for (unsigned page = 0; page < VIDEO_PAGES; page++)
      if (g_video_offset[page] && g_video_offset[page] != 1 + VIDEO_UNMAPPED) copy_video_page(page);
  g_draw_lines(gpu, line);
}

bool core_memory_install(void) {
  for (unsigned i = 0; i < sizeof(draw_lines_calls) / sizeof(*draw_lines_calls); i++)
    if (!core_patch_call(draw_lines_calls[i], DRAW_LINES, (void *)draw_lines)) return false;
  g_draw_lines = (void (*)(uint8_t *, uint32_t))core_patch_address(DRAW_LINES);
  /* The recompiler makes no use of the shortcut: from the stack, */
  return core_patch_word(0x966ec, 0x34000208, 0x14000010) && /* b .+0x40 */
         /* for other loads, */
         core_patch_word(0x9678c, 0x54001641, 0x140000b2) && /* b .+0x2c8 */
         /* for several registers, */
         core_patch_word(0x928dc, 0x54ffd681, 0x17fffeb4) && /* b .-0x530 */
         core_patch_word(0x923a8, 0x540029c0, 0xd503201f) && /* nop */
         /* and for what lies beside the code, which are loads like the others. */
         core_patch_word(0x96e64, 0x52800021, 0x2a1f03f4) && /* mov w20, wzr */
         core_patch_word(0x96e68, 0xaa1303e0, 0x52800039) && /* mov w25, #1 */
         core_patch_word(0x96e6c, 0x2a1803e2, 0x17fffe30);   /* b .-0x740 */
}

#endif
