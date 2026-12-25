#include "core_patch.h"

#include <string.h>

/* The host is out of reach of a `bl`. The jumps to it take the place of
 * getSnapshots16TopGreyscale, an export the host never calls. */
enum {
  JUMPS = 0x19d30,
  JUMPS_END = 0x19f5c,
  JUMP_BYTES = 16,
};

static so_module *g_module;
static uint32_t g_next_jump;

static uint32_t read_word(uint32_t at) {
  uint32_t word;
  memcpy(&word, (const uint8_t *)g_module->load_base + at, sizeof(word));
  return word;
}

static void write_word(uint32_t at, uint32_t word) {
  memcpy((uint8_t *)g_module->load_base + at, &word, sizeof(word));
}

static uint32_t branch_with_link(uint32_t from, uint32_t to) {
  return 0x94000000u | (((to - from) >> 2) & 0x03ffffffu);
}

static void write_jump(uint32_t at, void *function) {
  const uint64_t target = (uint64_t)(uintptr_t)function;
  write_word(at, 0x58000050u);     /* ldr x16, .+8 */
  write_word(at + 4, 0xd61f0200u); /* br x16 */
  write_word(at + 8, (uint32_t)target);
  write_word(at + 12, (uint32_t)(target >> 32));
}

void core_patch_begin(so_module *module) {
  g_module = module;
  g_next_jump = JUMPS;
}

bool core_patch_call(uint32_t at, uint32_t target, void *function) {
  return core_patch_insert_call(at, branch_with_link(at, target), function);
}

bool core_patch_insert_call(uint32_t at, uint32_t from, void *function) {
  if (read_word(at) != from || g_next_jump + JUMP_BYTES > JUMPS_END)
    return false;
  write_jump(g_next_jump, function);
  write_word(at, branch_with_link(at, g_next_jump));
  g_next_jump += JUMP_BYTES;
  return true;
}

bool core_patch_function(uint32_t at, uint32_t first, void *function) {
  if (read_word(at) != first) return false;
  write_jump(at, function);
  return true;
}

bool core_patch_word(uint32_t at, uint32_t from, uint32_t to) {
  if (read_word(at) != from) return false;
  write_word(at, to);
  return true;
}

void *core_patch_address(uint32_t offset) {
  return (uint8_t *)g_module->load_virtbase + offset;
}
