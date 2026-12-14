#include "drastic_game_fixes.h"

#include <stdint.h>
#include <string.h>

#include "core_patch.h"

/* r2.6.0.4a build 109. */
enum {
  /* While a brightness effect is selected, translucent 3D has to stay
   * translucent. With the effect at 0 the core drew it as if it were solid. */
  TRANSLUCENT_3D = 0x49090,
  TRANSLUCENT_3D_WRONG = 0x37380427, /* tbnz w7, #7, +0x84 */
  TRANSLUCENT_3D_RIGHT = 0x3718043c, /* tbnz w28, #3, +0x84 */

  /* Maps a bank of video memory. */
  REMAP_BANK = 0x39880,
  UNMAP_PAGES = 0x2122c,

  /* The video memory as the ARM9 sees it, in slots of 16 KiB. */
  VRAM_SLOT_BASE = 0xa0,    /* pointers; to each the offset in video memory is added */
  VRAM_SLOT_BANKS = 0x2224, /* 16 bits */
  VRAM_SLOT_TAG = 0x2a24,   /* 8 bits */
  BUS_ARM9_PAGES = 0xfba88,

  /* The second screen's sprites: 128 KiB that repeat up to the next region. */
  SPRITES_SLOT = 0x180,
  SPRITES_SLOTS = 8,
  SPRITES_BYTES = 0x20000,
  SPRITES_COPIES = 15,
  SPRITES_ADDRESS = 0x06600000,
};

static void (*g_remap_bank)(uint8_t *vram, uint8_t *data, unsigned bank, unsigned control, unsigned unmap);
static void (*g_unmap_pages)(void *pages, uint32_t address, uint32_t bytes);

static void *read_pointer(const uint8_t *at) {
  void *pointer;
  memcpy(&pointer, at, sizeof(pointer));
  return pointer;
}

static void repeat_sprites(uint8_t *vram) {
  uint8_t *base = vram + VRAM_SLOT_BASE + SPRITES_SLOT * 8;
  uint8_t *banks = vram + VRAM_SLOT_BANKS + SPRITES_SLOT * 2;
  uint8_t *tags = vram + VRAM_SLOT_TAG + SPRITES_SLOT;
  bool same = !memcmp(banks, banks + SPRITES_SLOTS * 2, SPRITES_SLOTS * 2) &&
              !memcmp(tags, tags + SPRITES_SLOTS, SPRITES_SLOTS);
  for (unsigned slot = 0; slot < SPRITES_SLOTS && same; slot++)
    same = (uint8_t *)read_pointer(base + slot * 8) - SPRITES_BYTES == read_pointer(base + (SPRITES_SLOTS + slot) * 8);
  if (same) return;

  for (unsigned copy = 1; copy <= SPRITES_COPIES; copy++) {
    for (unsigned slot = 0; slot < SPRITES_SLOTS; slot++) {
      const uint8_t *pointer = (uint8_t *)read_pointer(base + slot * 8) - copy * SPRITES_BYTES;
      memcpy(base + (copy * SPRITES_SLOTS + slot) * 8, &pointer, sizeof(pointer));
    }
    memcpy(banks + copy * SPRITES_SLOTS * 2, banks, SPRITES_SLOTS * 2);
    memcpy(tags + copy * SPRITES_SLOTS, tags, SPRITES_SLOTS);
  }
  g_unmap_pages(read_pointer((uint8_t *)read_pointer(vram) + BUS_ARM9_PAGES), SPRITES_ADDRESS + SPRITES_BYTES,
                SPRITES_COPIES * SPRITES_BYTES);
}

static void remap_bank(uint8_t *vram, uint8_t *data, unsigned bank, unsigned control, unsigned unmap) {
  g_remap_bank(vram, data, bank, control, unmap);
  repeat_sprites(vram);
}

bool drastic_game_fixes_install(so_module *module) {
  static const uint32_t remap_calls[] = {
    0x3980c, 0x39864, 0x3d6bc, 0x3d70c, 0x3d9f4, 0x3da44, 0x3da9c, 0x3daec,
  };
  (void)module;
  if (!core_patch_word(TRANSLUCENT_3D, TRANSLUCENT_3D_WRONG, TRANSLUCENT_3D_RIGHT)) return false;
  for (unsigned i = 0; i < sizeof(remap_calls) / sizeof(*remap_calls); i++)
    if (!core_patch_call(remap_calls[i], REMAP_BANK, (void *)remap_bank)) return false;
  g_remap_bank = (void (*)(uint8_t *, uint8_t *, unsigned, unsigned, unsigned))core_patch_address(REMAP_BANK);
  g_unmap_pages = (void (*)(void *, uint32_t, uint32_t))core_patch_address(UNMAP_PAGES);
  return true;
}
