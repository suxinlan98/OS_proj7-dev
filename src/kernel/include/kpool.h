// SPDX-License-Identifier: BSD-2-Clause
//
// Dynamic 4 KiB page-chunked kernel object pool with static OOM reserve.
//
// Chunk 0 is a caller-provided static array (never kfree'd) whose last
// `svc_reserve` slots are held back for privileged OOM recovery callers.
// Chunks 1..max_chunks-1 are 4 KiB pages allocated on demand via kalloc()
// outside spinlocks and detached by kpool_free_locked() as soon as a dynamic
// chunk's 64-bit used_mask drops to 0 so the caller kfree()s it outside locks.
//

#ifndef _KERNEL_KPOOL_H_
#define _KERNEL_KPOOL_H_

#include "types.h"

#define KPOOL_MAX_SLOTS_PER_CHUNK 64U

#define KPOOL_SLOTS_PER_PAGE(obj_sz) \
  (((PGSIZE) / (obj_sz)) > KPOOL_MAX_SLOTS_PER_CHUNK \
    ? KPOOL_MAX_SLOTS_PER_CHUNK : ((PGSIZE) / (obj_sz)))

#define KPOOL_DYN_NEED(max_objs, static_cap) \
  ((max_objs) > (static_cap) ? ((max_objs) - (static_cap)) : 0U)

#define KPOOL_DYN_CHUNKS(max_objs, static_cap, obj_sz) \
  ((KPOOL_DYN_NEED(max_objs, static_cap) + KPOOL_SLOTS_PER_PAGE(obj_sz) - 1U) / \
   KPOOL_SLOTS_PER_PAGE(obj_sz))

#define KPOOL_MAX_CHUNKS(max_objs, static_cap, obj_sz) \
  (1U + KPOOL_DYN_CHUNKS(max_objs, static_cap, obj_sz))

#define KPOOL_TOTAL_SLOTS(max_objs, static_cap, obj_sz) \
  ((static_cap) + KPOOL_DYN_CHUNKS(max_objs, static_cap, obj_sz) * KPOOL_SLOTS_PER_PAGE(obj_sz))

typedef void (*kpool_init_slot_fn)(void *obj, int id);

struct kpool {
  uint               obj_size;
  uint               slots_per_page;
  uint               static_cap;
  uint               svc_reserve;
  uint               max_chunks;
  void             **chunks;
  uint64            *used_mask;
  kpool_init_slot_fn init_slot;
};

void  kpool_init(struct kpool *pool, uint obj_size,
                 void *static_buf, uint static_cap, uint svc_reserve,
                 void **chunks, uint64 *used_mask, uint max_chunks,
                 kpool_init_slot_fn init_slot);
void *kpool_alloc_locked(struct kpool *pool, int allow_reserve,
                         int *id_out, int *can_grow_out);
int   kpool_install_page_locked(struct kpool *pool, void *page);
void *kpool_get_locked(const struct kpool *pool, int id);
void *kpool_free_locked(struct kpool *pool, int id);
void *kpool_next_used_locked(const struct kpool *pool, int *cursor_io);

#endif // _KERNEL_KPOOL_H_
