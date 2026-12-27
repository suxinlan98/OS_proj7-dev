// SPDX-License-Identifier: BSD-2-Clause
//
// Dynamic 4 KiB page-chunked kernel object pool with static OOM reserve.
//
// Chunk 0 is static [0, static_cap) with top svc_reserve slots held for OOM
// callers; chunks 1..max_chunks-1 are 4 KiB pages. *_locked helpers never call
// kalloc()/kfree() so callers allocate/free chunk pages outside spinlocks.
//

#include "types.h"
#include "param.h"
#include "riscv.h"
#include "spinlock.h"
#include "kpool.h"
#include "defs.h"

static inline uint64
chunk_low_mask(uint nbits)
{
  if(nbits == 0)
    return 0ULL;
  if(nbits >= 64U)
    return ~0ULL;
  return (1ULL << nbits) - 1ULL;
}

static inline uint
ctz64(uint64 x)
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
find_free_bit(uint64 used, uint lo, uint hi)
{
  if(lo >= hi)
    return -1;
  uint64 range_mask = chunk_low_mask(hi) & ~chunk_low_mask(lo);
  uint64 free_bits = (~used) & range_mask;
  if(free_bits == 0)
    return -1;
  return (int)ctz64(free_bits);
}

void
kpool_init(struct kpool *pool, uint obj_size,
           void *static_buf, uint static_cap, uint svc_reserve,
           void **chunks, uint64 *used_mask, uint max_chunks,
           kpool_init_slot_fn init_slot)
{
  if(pool == 0 || obj_size == 0 || obj_size > PGSIZE ||
     static_buf == 0 || static_cap == 0 ||
     static_cap > KPOOL_MAX_SLOTS_PER_CHUNK ||
     svc_reserve > static_cap ||
     chunks == 0 || used_mask == 0 || max_chunks < 1U)
    panic("kpool_init");

  uint spp = KPOOL_SLOTS_PER_PAGE(obj_size);
  if(spp == 0)
    panic("kpool_init: slots_per_page");

  pool->obj_size = obj_size;
  pool->slots_per_page = spp;
  pool->static_cap = static_cap;
  pool->svc_reserve = svc_reserve;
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

// Order: normal static -> dynamic chunks -> OOM reserve (if allow_reserve).
void *
kpool_alloc_locked(struct kpool *pool, int allow_reserve,
                   int *id_out, int *can_grow_out)
{
  if(can_grow_out)
    *can_grow_out = 0;

  uint c0_norm = pool->static_cap - pool->svc_reserve;
  int bit = find_free_bit(pool->used_mask[0], 0, c0_norm);
  if(bit >= 0){
    pool->used_mask[0] |= (1ULL << bit);
    if(id_out)
      *id_out = bit;
    return (char *)pool->chunks[0] + (uint)bit * pool->obj_size;
  }

  int free_chunk = 0;
  for(uint c = 1; c < pool->max_chunks; c++){
    void *chunk = pool->chunks[c];
    if(chunk == 0){
      free_chunk = 1;
      continue;
    }
    bit = find_free_bit(pool->used_mask[c], 0, pool->slots_per_page);
    if(bit >= 0){
      pool->used_mask[c] |= (1ULL << bit);
      if(id_out)
        *id_out = (int)(pool->static_cap + (c - 1U) * pool->slots_per_page + (uint)bit);
      return (char *)chunk + (uint)bit * pool->obj_size;
    }
  }

  if(allow_reserve){
    bit = find_free_bit(pool->used_mask[0], c0_norm, pool->static_cap);
    if(bit >= 0){
      pool->used_mask[0] |= (1ULL << bit);
      if(id_out)
        *id_out = bit;
      return (char *)pool->chunks[0] + (uint)bit * pool->obj_size;
    }
  }

  if(can_grow_out)
    *can_grow_out = free_chunk;
  return 0;
}

int
kpool_install_page_locked(struct kpool *pool, void *page)
{
  if(page == 0)
    return -1;

  for(uint c = 1; c < pool->max_chunks; c++){
    if(pool->chunks[c] == 0){
      memset(page, 0, PGSIZE);
      if(pool->init_slot != 0){
        int base_id = (int)(pool->static_cap + (c - 1U) * pool->slots_per_page);
        for(uint i = 0; i < pool->slots_per_page; i++)
          pool->init_slot((char *)page + i * pool->obj_size, base_id + (int)i);
      }
      pool->chunks[c] = page;
      pool->used_mask[c] = 0;
      return 0;
    }
  }
  return -1;
}

void *
kpool_get_locked(const struct kpool *pool, int id)
{
  if(id < 0)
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

// Returns emptied dynamic chunk page (c >= 1) for caller to kfree() unlocked.
void *
kpool_free_locked(struct kpool *pool, int id)
{
  if(id < 0)
    panic("kpool_free_locked: negative id");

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
      panic("kpool_free_locked: out of range");
  }

  if(pool->chunks[c] == 0 || (pool->used_mask[c] & (1ULL << bit)) == 0)
    panic("kpool_free_locked: double free");

  pool->used_mask[c] &= ~(1ULL << bit);
  if(c >= 1U && pool->used_mask[c] == 0){
    void *free_page = pool->chunks[c];
    pool->chunks[c] = 0;
    return free_page;
  }
  return 0;
}

void *
kpool_next_used_locked(const struct kpool *pool, int *cursor_io)
{
  int id = *cursor_io;
  if(id < 0)
    id = 0;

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
    uint64 rem = mask & ~chunk_low_mask(start_bit);
    if(rem == 0)
      continue;
    uint bit = ctz64(rem);
    int found_id = (c == 0)
                     ? (int)bit
                     : (int)(pool->static_cap + (c - 1U) * pool->slots_per_page + bit);
    *cursor_io = found_id + 1;
    return (char *)chunk + bit * pool->obj_size;
  }
  return 0;
}
