// SPDX-License-Identifier: BSD-2-Clause
//
// Dynamic 4 KiB page-chunked user-space object pool with static OOM reserve.
//
// Single-threaded user-space counterpart of src/kernel/include/kpool.h:
//   - Chunk 0 is a caller-provided static array (never freed), guaranteeing
//     allocation-free progress under zero-free-page OOM conditions.
//   - Chunks 1..max_chunks-1 are 4 KiB pages allocated on demand via
//     upage_alloc() and returned immediately via upage_free() as soon as a
//     dynamic chunk's 64-bit used_mask drops to 0.
//   - Live object addresses never move across growth or shrink.
//

#ifndef _USER_UPOOL_H_
#define _USER_UPOOL_H_

#include "kernel/include/types.h"
#include "user/lib/upage.h"

// Single uint64 bitmap caps slots per chunk at 64.
#define UPOOL_MAX_SLOTS_PER_CHUNK 64U

#define UPOOL_SLOTS_PER_PAGE(obj_sz) \
  (((UPAGE_SIZE) / (obj_sz)) > UPOOL_MAX_SLOTS_PER_CHUNK \
    ? UPOOL_MAX_SLOTS_PER_CHUNK : ((UPAGE_SIZE) / (obj_sz)))

#define UPOOL_DYN_NEED(max_objs, static_cap) \
  ((max_objs) > (static_cap) ? ((max_objs) - (static_cap)) : 0U)

#define UPOOL_DYN_CHUNKS(max_objs, static_cap, obj_sz) \
  ((UPOOL_DYN_NEED(max_objs, static_cap) + UPOOL_SLOTS_PER_PAGE(obj_sz) - 1U) / \
   UPOOL_SLOTS_PER_PAGE(obj_sz))

#define UPOOL_MAX_CHUNKS(max_objs, static_cap, obj_sz) \
  (1U + UPOOL_DYN_CHUNKS(max_objs, static_cap, obj_sz))

#define UPOOL_TOTAL_SLOTS(max_objs, static_cap, obj_sz) \
  ((static_cap) + UPOOL_DYN_CHUNKS(max_objs, static_cap, obj_sz) * UPOOL_SLOTS_PER_PAGE(obj_sz))

// Optional hook invoked on init, alloc, and free to set slot invariants.
typedef void (*upool_init_slot_fn)(void *obj, int id);

struct upool {
  uint               obj_size;
  uint               slots_per_page;
  uint               static_cap;
  uint               max_objs;
  uint               max_chunks;
  void             **chunks;
  uint64            *used_mask;
  upool_init_slot_fn init_slot;
};

static inline uint64
upool_low_mask(uint nbits)
{
  if(nbits == 0)
    return 0ULL;
  if(nbits >= 64U)
    return ~0ULL;
  return (1ULL << nbits) - 1ULL;
}

static inline uint
upool_ctz64(uint64 x)
{
  uint n = 0;
  if((x & 0xffffffffULL) == 0){ n += 32U; x >>= 32; }
  if((x & 0xffffULL) == 0)    { n += 16U; x >>= 16; }
  if((x & 0xffULL) == 0)      { n += 8U;  x >>= 8;  }
  if((x & 0xfULL) == 0)       { n += 4U;  x >>= 4;  }
  if((x & 0x3ULL) == 0)       { n += 2U;  x >>= 2;  }
  if((x & 0x1ULL) == 0)       { n += 1U; }
  return n;
}

static inline int
upool_find_free_bit(uint64 used, uint lo, uint hi)
{
  if(lo >= hi)
    return -1;
  uint64 range_mask = upool_low_mask(hi) & ~upool_low_mask(lo);
  uint64 free_bits = (~used) & range_mask;
  if(free_bits == 0)
    return -1;
  return (int)upool_ctz64(free_bits);
}

static inline void
upool_init(struct upool *pool, uint obj_size,
           void *static_buf, uint static_cap, uint max_objs,
           void **chunks, uint64 *used_mask, uint max_chunks,
           upool_init_slot_fn init_slot)
{
  if(pool == 0 || obj_size == 0 || obj_size > UPAGE_SIZE ||
     static_buf == 0 || static_cap == 0 ||
     static_cap > UPOOL_MAX_SLOTS_PER_CHUNK ||
     max_objs < static_cap ||
     chunks == 0 || used_mask == 0 || max_chunks < 1U)
    exit(1);

  uint spp = UPOOL_SLOTS_PER_PAGE(obj_size);
  if(spp == 0)
    exit(1);

  pool->obj_size = obj_size;
  pool->slots_per_page = spp;
  pool->static_cap = static_cap;
  pool->max_objs = max_objs;
  pool->max_chunks = max_chunks;
  pool->chunks = chunks;
  pool->used_mask = used_mask;
  pool->init_slot = init_slot;

  memset(static_buf, 0, (uint)(static_cap * obj_size));
  memset(chunks, 0, (uint)(max_chunks * sizeof(void *)));
  memset(used_mask, 0, (uint)(max_chunks * sizeof(uint64)));
  chunks[0] = static_buf;

  if(init_slot != 0){
    for(uint i = 0; i < static_cap; i++)
      init_slot((char *)static_buf + i * obj_size, (int)i);
  }
}

// Allocates from chunk 0, then mapped chunks, else demand-maps a 4 KiB page.
static inline void *
upool_alloc(struct upool *pool, int *id_out)
{
  if(pool == 0)
    return 0;

  uint c0_lim = (pool->max_objs < pool->static_cap) ? pool->max_objs : pool->static_cap;
  int bit = upool_find_free_bit(pool->used_mask[0], 0, c0_lim);
  if(bit >= 0){
    pool->used_mask[0] |= (1ULL << bit);
    void *obj = (char *)pool->chunks[0] + (uint)bit * pool->obj_size;
    memset(obj, 0, pool->obj_size);
    if(pool->init_slot != 0)
      pool->init_slot(obj, bit);
    if(id_out != 0)
      *id_out = bit;
    return obj;
  }

  int empty_c = -1;
  for(uint c = 1U; c < pool->max_chunks; c++){
    uint base = pool->static_cap + (c - 1U) * pool->slots_per_page;
    if(base >= pool->max_objs)
      break;
    void *chunk = pool->chunks[c];
    if(chunk == 0){
      if(empty_c < 0)
        empty_c = (int)c;
      continue;
    }
    uint rem = pool->max_objs - base;
    uint lim = (rem < pool->slots_per_page) ? rem : pool->slots_per_page;
    bit = upool_find_free_bit(pool->used_mask[c], 0, lim);
    if(bit >= 0){
      pool->used_mask[c] |= (1ULL << bit);
      int id = (int)(base + (uint)bit);
      void *obj = (char *)chunk + (uint)bit * pool->obj_size;
      memset(obj, 0, pool->obj_size);
      if(pool->init_slot != 0)
        pool->init_slot(obj, id);
      if(id_out != 0)
        *id_out = id;
      return obj;
    }
  }

  if(empty_c < 1)
    return 0;

  void *page = upage_alloc();
  if(page == 0)
    return 0;

  uint c = (uint)empty_c;
  int base_id = (int)(pool->static_cap + (c - 1U) * pool->slots_per_page);
  if(pool->init_slot != 0){
    for(uint i = 0; i < pool->slots_per_page; i++)
      pool->init_slot((char *)page + i * pool->obj_size, base_id + (int)i);
  }
  pool->chunks[c] = page;
  pool->used_mask[c] = 1ULL;
  if(id_out != 0)
    *id_out = base_id;
  return page;
}

static inline void *
upool_get(const struct upool *pool, int id)
{
  if(pool == 0 || id < 0 || (uint)id >= pool->max_objs)
    return 0;

  uint c;
  uint bit;
  if((uint)id < pool->static_cap){
    c = 0;
    bit = (uint)id;
  } else {
    uint rel = (uint)id - pool->static_cap;
    c = 1U + rel / pool->slots_per_page;
    bit = rel % pool->slots_per_page;
    if(c >= pool->max_chunks)
      return 0;
  }

  void *chunk = pool->chunks[c];
  if(chunk == 0 || (pool->used_mask[c] & (1ULL << bit)) == 0)
    return 0;
  return (char *)chunk + bit * pool->obj_size;
}

// Unmaps dynamic chunks immediately once empty; chunk 0 is never freed.
static inline void
upool_free(struct upool *pool, int id)
{
  if(pool == 0 || id < 0 || (uint)id >= pool->max_objs)
    exit(1);

  uint c;
  uint bit;
  if((uint)id < pool->static_cap){
    c = 0;
    bit = (uint)id;
  } else {
    uint rel = (uint)id - pool->static_cap;
    c = 1U + rel / pool->slots_per_page;
    bit = rel % pool->slots_per_page;
    if(c >= pool->max_chunks)
      exit(1);
  }

  void *chunk = pool->chunks[c];
  if(chunk == 0 || (pool->used_mask[c] & (1ULL << bit)) == 0)
    exit(1);

  memset((char *)chunk + bit * pool->obj_size, 0, pool->obj_size);
  if(pool->init_slot != 0)
    pool->init_slot((char *)chunk + bit * pool->obj_size, id);

  pool->used_mask[c] &= ~(1ULL << bit);
  if(c >= 1U && pool->used_mask[c] == 0){
    pool->chunks[c] = 0;
    upage_free(chunk);
  }
}

// Advances *cursor_io past the returned slot ID; returns 0 at end.
static inline void *
upool_next_used(const struct upool *pool, int *cursor_io)
{
  if(pool == 0 || cursor_io == 0)
    return 0;

  int id = *cursor_io;
  if(id < 0)
    id = 0;
  if((uint)id >= pool->max_objs)
    return 0;

  uint c;
  uint start_bit;
  if((uint)id < pool->static_cap){
    c = 0;
    start_bit = (uint)id;
  } else {
    uint rel = (uint)id - pool->static_cap;
    c = 1U + rel / pool->slots_per_page;
    start_bit = rel % pool->slots_per_page;
  }

  for(; c < pool->max_chunks; c++, start_bit = 0){
    void *chunk = pool->chunks[c];
    uint64 mask = pool->used_mask[c];
    if(chunk == 0 || mask == 0)
      continue;
    uint64 rem = mask & ~upool_low_mask(start_bit);
    if(rem == 0)
      continue;
    uint bit = upool_ctz64(rem);
    int found_id = (c == 0)
                     ? (int)bit
                     : (int)(pool->static_cap + (c - 1U) * pool->slots_per_page + bit);
    if((uint)found_id >= pool->max_objs)
      return 0;
    *cursor_io = found_id + 1;
    return (char *)chunk + bit * pool->obj_size;
  }
  return 0;
}

#endif // _USER_UPOOL_H_
