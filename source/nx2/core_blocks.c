/* The core's table of translated blocks on the Switch 2. Code is executable,
 * and readable where it runs, only once kaiHEN has copied it there: so the
 * functions that look blocks up while others are being translated use the
 * writable copy. */
#ifdef __SWITCH2__

#include <string.h>

#include <switch.h>

#include "../core_patch.h"
#include "../drastic_jit.h"
#include "core_memory.h"

/* r2.6.0.4a build 109. */
enum {
  TRANSLATE = 0x36584,
  LOOKUP = 0x35fe8,        /* and translate, from the emulation */
  LOOKUP_NESTED = 0x37af4, /* from a translation that follows a branch */
  LOAD_RECORD = 0x37848,   /* the place of a nested block's record */
  FIND_RECORD = 0x37858,
  /* In a CPU: */
  CPU_CACHE = 0x80, /* two tables of 1024: addresses and blocks */
  CPU_CODE = 8328,
  CPU_IS_ARM9 = 8460,
  CPU_ITCM_ARM = 8816,
  CPU_ITCM_THUMB = 8824,
  /* From the start of the code: */
  MAIN_BLOCKS = 0x1300000,
  OTHER_BLOCKS = 0x1380000,
  RECORDS = 0x13a0000,
  BRANCHES = 0x1420030,
  BRANCH_COUNT = 0x14a0030,
  ADDRESS_COUNT = 0x14c0034,
  ITCM_USES = 0x14d8038,
  RECORD_CURSOR = 0x14fa140,
};

typedef struct {
  uint32_t address, block, address_2, block_2; /* block_2 starts a list */
} Bucket;

/* A block has the place of its record before its code. */
typedef struct {
  uint32_t next, address, block;
} Record;

typedef struct {
  uint32_t *site;
  uint32_t address, unused;
} Branch;

static uint8_t *(*g_translate)(uint8_t *cpu, uint32_t address, uint32_t thumb);

static uint8_t *code_of(const uint8_t *cpu) {
  uint8_t *code;
  memcpy(&code, cpu + CPU_CODE, sizeof(code));
  return code;
}

static uint32_t read_code(const uint8_t *code, uint32_t offset) {
  uint32_t word;
  memcpy(&word, core_code_writable(code + offset), sizeof(word));
  return word;
}

static uint32_t *itcm_block(const uint8_t *cpu, uint32_t address) {
  uint32_t *blocks;
  if ((address >> 25) || *(const uint32_t *)(cpu + CPU_IS_ARM9) != 1) return NULL;
  memcpy(&blocks, cpu + (address & 1 ? CPU_ITCM_THUMB : CPU_ITCM_ARM), sizeof(blocks));
  return &blocks[address & 1 ? address >> 1 & 0x3fff : address >> 2 & 0x1fff];
}

static Bucket *bucket_of(uint8_t *code, uint32_t address) {
  return (address & 0xff000000u) == 0x02000000u ? (Bucket *)(code + MAIN_BLOCKS) + (address >> 2 & 0x7fff)
                                                : (Bucket *)(code + OTHER_BLOCKS) + (address >> 2 & 0x1fff);
}

static uint32_t find_block(const uint8_t *cpu, uint32_t address) {
  uint8_t *code = code_of(cpu);
  const uint32_t *itcm = itcm_block(cpu, address);
  if (itcm) return *itcm;
  const Bucket *bucket = bucket_of(code, address);
  if (bucket->address == address) return bucket->block;
  if (bucket->address_2 == address || !bucket->block_2) return bucket->block_2;
  for (uint32_t next = read_code(code, read_code(code, bucket->block_2 - 4)); next;
       next = read_code(code, next + offsetof(Record, next)))
    if (read_code(code, next + offsetof(Record, address)) == address)
      return read_code(code, next + offsetof(Record, block));
  return 0;
}

static void add_block(const uint8_t *cpu, uint32_t address, uint32_t block) {
  uint8_t *code = code_of(cpu);
  uint32_t *itcm = itcm_block(cpu, address);
  if (itcm) {
    *itcm = block;
    uint8_t *uses = code + ITCM_USES + (address >> 2 & 0x1fff);
    if (!(address & 1) && *uses >= 9) *uses |= 0x80;
    return;
  }
  Bucket *bucket = bucket_of(code, address);
  if (!bucket->block) {
    bucket->address = address;
    bucket->block = block;
  } else if (!bucket->block_2) {
    bucket->address_2 = address;
    bucket->block_2 = block;
  } else {
    uint32_t last = read_code(code, bucket->block_2 - 4);
    for (uint32_t next; (next = read_code(code, last)); last = next) {}
    const uint32_t record = read_code(code, block - 4);
    uint8_t *link = core_code_writable(code + last);
    memcpy(link, &record, sizeof(record));
    core_code_changed(link, sizeof(record));
  }
}

static uint8_t *lookup_nested(uint8_t *cpu, uint32_t address) {
  uint8_t *code = code_of(cpu);
  const uint32_t found = find_block(cpu, address);
  if (found) return code + found;
  uint8_t *block = g_translate(cpu, address & ~1u, address & 1);
  if (block) add_block(cpu, address, (uint32_t)(block - code));
  return block;
}

static uint8_t *lookup(uint8_t *cpu, uint32_t address);

static void link_branches(uint8_t *cpu) {
  uint8_t *code = code_of(cpu);
  uint32_t count;
  memcpy(&count, code + BRANCH_COUNT, sizeof(count));
  for (const Branch *branch = (const Branch *)(code + BRANCHES); count; count--, branch++) {
    uint32_t *site = branch->site;
    const uint8_t *block = lookup(cpu, branch->address);
    if (!block) continue;
    const uint32_t distance = (uint32_t)(block - (const uint8_t *)site);
    *site = (*site & 0xfc000000u) | (distance >> 2 & 0x03ffffffu);
    core_code_changed(site, sizeof(*site));
  }
}

static uint8_t *lookup(uint8_t *cpu, uint32_t address) {
  uint8_t *code = code_of(cpu);
  uint32_t offset = find_block(cpu, address);
  if (!offset) {
    uint8_t *records = code + RECORDS;
    memcpy(code + RECORD_CURSOR, &records, sizeof(records));
    memset(code + BRANCH_COUNT, 0, 4);
    memset(code + ADDRESS_COUNT, 0, 4);
    const uint8_t *block = g_translate(cpu, address & ~1u, address & 1);
    if (block) {
      offset = (uint32_t)(block - code);
      add_block(cpu, address, offset);
      link_branches(cpu);
    }
    if (!core_code_publish()) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_BadInput));
    if (!block) return NULL;
  }
  uint32_t *cache = (uint32_t *)(cpu + CPU_CACHE) + (address >> 2 & 0x3ff);
  cache[0] = address;
  cache[1024] = offset;
  return code + offset;
}

bool core_blocks_install(void) {
  g_translate = (uint8_t * (*)(uint8_t *, uint32_t, uint32_t)) core_patch_address(TRANSLATE);
  return core_patch_function(LOOKUP, 0xd10243ff, (void *)lookup) &&
         core_patch_function(LOOKUP_NESTED, 0xf81c0ff7, (void *)lookup_nested) &&
         core_patch_insert_call(LOAD_RECORD, 0xb85fc008, (void *)drastic_jit_load_record) &&
         core_patch_insert_call(FIND_RECORD, 0x8b080328, (void *)drastic_jit_find_record);
}

#endif
