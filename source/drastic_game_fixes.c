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

  /* Commands to a game card's save chip, from the ARM9 and the ARM7. */
  SAVE_TRANSFER = 0x78010,
  SAVE_TRANSFER_ARM9 = 0x237ac,
  SAVE_TRANSFER_ARM7 = 0x252f8,
  SAVE_DESELECT = 0x78410,

  /* Where 8 bit writes are kept: those of the ARM9, and the ARM7's to the game card. */
  STORE_ARM9 = 0x23b60,
  STORE_ARM7_CARD = 0x25074,

  BUS_IO9 = 0x1b070,
  BUS_CARD = 0xfd4b8, /* pointer */
  CARD_SAVE = 0x59f0,
  SAVE_TYPE = 0x2400,
  SAVE_ADDRESS_MASK = 0x2408,
  SAVE_STATE = 0x242a, /* 8 bits */
  SAVE_STATUS = 0x242b,
  SAVE_TYPE_EEPROM = 2,
  SAVE_STATE_IDLE = 0,
  SAVE_STATE_READ_STATUS = 3,
  SAVE_STATE_UNKNOWN_COMMAND = 8, /* not used by the core */

  AUXSPICNT_HIGH = 0x1a1,
  AUXSPICNT_SAVE_CHIP = 0x20,

  /* Where the recompiler makes the operands of SMLALBB, SMLALBT, SMLALTB and SMLALTT. */
  SMLAL_RM = 0x934e8,
  SMLAL_RS = 0x94814,
  /* And where it doubles Rn for QDADD and QDSUB, and adds it for QADD and QDADD. */
  QDADD_DOUBLE = 0x94c3c,
  QADD_ADD = 0x94c7c,
};

static void (*g_remap_bank)(uint8_t *vram, uint8_t *data, unsigned bank, unsigned control, unsigned unmap);
static void (*g_unmap_pages)(void *pages, uint32_t address, uint32_t bytes);
static uint32_t (*g_save_transfer)(uint8_t *save, uint32_t value);
static void (*g_save_deselect)(uint8_t *save);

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

/* An 8 KiB EEPROM has no ID and no write protection until a game sets it. The core
 * gave it both, and Dementium II took its own save for a broken one. */
static uint32_t save_transfer(uint8_t *save, uint32_t value) {
  uint32_t type, mask;
  memcpy(&type, save + SAVE_TYPE, sizeof(type));
  memcpy(&mask, save + SAVE_ADDRESS_MASK, sizeof(mask));
  if (type == SAVE_TYPE_EEPROM && mask == 0x1fff) {
    if (save[SAVE_STATE] == SAVE_STATE_READ_STATUS) return save[SAVE_STATUS];
    if (save[SAVE_STATE] == SAVE_STATE_IDLE && (value == 0x00 || value == 0x9f))
      save[SAVE_STATE] = SAVE_STATE_UNKNOWN_COMMAND;
    if (save[SAVE_STATE] == SAVE_STATE_UNKNOWN_COMMAND) return 0xff;
  }
  return g_save_transfer(save, value);
}

/* Turning the save chip off ends its command. The core missed that when a game writes 8 bits. */
static void store_io_byte(uint8_t *bus, uint32_t address, uint32_t value) {
  uint8_t *at = bus + BUS_IO9 + (address & 0x7fff);
  if (address == AUXSPICNT_HIGH && (*at & AUXSPICNT_SAVE_CHIP) && !(value & AUXSPICNT_SAVE_CHIP))
    g_save_deselect((uint8_t *)read_pointer(bus + BUS_CARD) + CARD_SAVE);
  *at = (uint8_t)value;
}

static bool fix_save_chip(void) {
  return core_patch_call(SAVE_TRANSFER_ARM9, SAVE_TRANSFER, (void *)save_transfer) &&
         core_patch_call(SAVE_TRANSFER_ARM7, SAVE_TRANSFER, (void *)save_transfer) &&
         core_patch_word(STORE_ARM9, 0x12003aa8, 0xaa1303e0) &&           /* mov x0, x19 */
         core_patch_word(STORE_ARM9 + 4, 0x52960e09, 0x2a1503e1) &&       /* mov w1, w21 */
         core_patch_word(STORE_ARM9 + 8, 0x8b080268, 0x2a1403e2) &&       /* mov w2, w20 */
         core_patch_insert_call(STORE_ARM9 + 12, 0x72a00029, (void *)store_io_byte) &&
         core_patch_word(STORE_ARM9 + 16, 0x38296914, 0xd503201f) &&      /* nop */
         core_patch_word(STORE_ARM7_CARD, 0x52960e09, 0xaa1403e0) &&      /* mov x0, x20 */
         core_patch_word(STORE_ARM7_CARD + 4, 0x8b354288, 0x2a1503e1) &&  /* mov w1, w21 */
         core_patch_word(STORE_ARM7_CARD + 8, 0x72a00029, 0x2a1303e2) &&  /* mov w2, w19 */
         core_patch_insert_call(STORE_ARM7_CARD + 12, 0x38296913, (void *)store_io_byte);
}

/* The recompiler shifted both operands one bit too far, and never took the upper half of Rm. */
static bool fix_smlal_halves(void) {
  return core_patch_word(SMLAL_RM, 0x528f8015, 0x52878015) &&       /* mov w21, #0x3c00 */
         core_patch_word(SMLAL_RM + 8, 0x72a26035, 0x72a26015) &&   /* movk w21, #0x1300, lsl #16: sxth */
         core_patch_word(SMLAL_RS, 0x528f802b, 0x5287802b) &&       /* mov w11, #0x3c01 */
         core_patch_word(SMLAL_RS + 4, 0x72a2620b, 0x72a2600b) &&   /* movk w11, #0x1300, lsl #16: sxth */
         core_patch_word(SMLAL_RS + 8, 0x5287802d, 0x36300054) &&   /* tbz w20, #6, .+8 */
         core_patch_word(SMLAL_RS + 12, 0x721a029f, 0x1144116b) &&  /* add w11, w11, #0x104, lsl #12: asr #16 */
         core_patch_word(SMLAL_RS + 16, 0x72a2602d, 0x36280054) &&  /* tbz w20, #5, .+8 */
         core_patch_word(SMLAL_RS + 20, 0x3210016b, 0x114412b5) &&  /* add w21, w21, #0x104, lsl #12: asr #16 */
         core_patch_word(SMLAL_RS + 24, 0x1a8b01ab, 0xd503201f);    /* nop */
}

/* Rn was added without its sign, so QADD of a negative value gave 0x7fffffff. The doubled Rn was not used. */
static bool fix_qadd(void) {
  return core_patch_word(QADD_ADD, 0x5288000e, 0x5298000e) &&          /* mov w14, #0xc000: sxtw */
         core_patch_word(QDADD_DOUBLE, 0x53103ec9, 0x53103ecb) &&      /* lsl w11, w22, #16 */
         core_patch_word(QDADD_DOUBLE + 8, 0x2a0903eb, 0x52a00029);    /* mov w9, #0x10000: w1 */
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
  if (!fix_save_chip() || !fix_smlal_halves() || !fix_qadd()) return false;
  g_save_transfer = (uint32_t (*)(uint8_t *, uint32_t))core_patch_address(SAVE_TRANSFER);
  g_save_deselect = (void (*)(uint8_t *))core_patch_address(SAVE_DESELECT);
  return true;
}
