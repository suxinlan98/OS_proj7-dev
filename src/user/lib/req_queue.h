// SPDX-License-Identifier: BSD-2-Clause
//
// Dynamic OOM-safe FIFO circular queue of struct ipc_request_msg envelopes
// for single-threaded user-space servers (procd, vfsd, etc.).
//
// Holds value-copied deferred request/rcvid envelopes only (never kernel IPC
// object pointers). An inline 16-slot static reserve guarantees progress under
// zero-free-page OOM conditions without heap allocation; bursts beyond 16 items
// grow on demand in page-sized sbrk() increments and release all dynamic pages
// directly back to the kernel via negative sbrk() once drained so idle daemons
// retain zero extra physical pages across stress bursts.
//

#ifndef _USER_REQ_QUEUE_H_
#define _USER_REQ_QUEUE_H_

#include "kernel/include/types.h"
#include "kernel/include/ipc.h"

#define REQ_QUEUE_STATIC_CAP  16U
#define REQ_QUEUE_GROW_MIN    64U
#define REQ_QUEUE_PAGE_SZ     4096U
#define REQ_QUEUE_MAX_BYTES   0x40000000U

_Static_assert(REQ_QUEUE_STATIC_CAP > 0, "REQ_QUEUE_STATIC_CAP must be positive");
_Static_assert(REQ_QUEUE_GROW_MIN > REQ_QUEUE_STATIC_CAP,
               "REQ_QUEUE_GROW_MIN must exceed static OOM reserve");

struct req_queue {
  struct ipc_request_msg *buf;
  uint                    cap;
  uint                    head;
  uint                    cnt;
  uint                    alloc_bytes;
  struct ipc_request_msg  static_buf[REQ_QUEUE_STATIC_CAP];
};

static inline void
req_queue_init(struct req_queue *q)
{
  if(q == 0)
    return;
  q->buf = q->static_buf;
  q->cap = REQ_QUEUE_STATIC_CAP;
  q->head = 0;
  q->cnt = 0;
  q->alloc_bytes = 0;
}

static inline void
req_queue_ensure_init(struct req_queue *q)
{
  if(q->buf == 0)
    req_queue_init(q);
}

static inline uint
req_queue_len(const struct req_queue *q)
{
  return (q != 0) ? q->cnt : 0;
}

static inline int
req_queue_empty(const struct req_queue *q)
{
  return q == 0 || q->cnt == 0;
}

static inline void
req_queue_try_shrink_empty(struct req_queue *q)
{
  if(q->cnt != 0 || q->buf == 0 || q->buf == q->static_buf)
    return;
  char *brk = sbrk(0);
  if(brk != SBRK_ERROR && (char *)q->buf + q->alloc_bytes == brk){
    (void)sbrk(-(int)q->alloc_bytes);
    q->buf = q->static_buf;
    q->cap = REQ_QUEUE_STATIC_CAP;
    q->head = 0;
    q->alloc_bytes = 0;
  } else {
    q->head = 0;
  }
}

static inline int
req_queue_push(struct req_queue *q, const struct ipc_request_msg *req)
{
  if(q == 0 || req == 0)
    return -1;
  req_queue_ensure_init(q);

  if(q->cnt == q->cap){
    uint old_cap = q->cap;
    uint min_cap = (old_cap <= REQ_QUEUE_STATIC_CAP) ? REQ_QUEUE_GROW_MIN : (old_cap * 2U);
    if(min_cap <= old_cap ||
       min_cap > (REQ_QUEUE_MAX_BYTES / (uint)sizeof(struct ipc_request_msg)))
      return -1;

    uint need_bytes = min_cap * (uint)sizeof(struct ipc_request_msg);
    if(need_bytes > REQ_QUEUE_MAX_BYTES - (REQ_QUEUE_PAGE_SZ - 1U))
      return -1;
    uint new_bytes = (need_bytes + REQ_QUEUE_PAGE_SZ - 1U) & ~(REQ_QUEUE_PAGE_SZ - 1U);
    uint new_cap = new_bytes / (uint)sizeof(struct ipc_request_msg);

    char *brk = sbrk(0);
    if(brk == SBRK_ERROR)
      return -1;

    if(q->buf != q->static_buf && (char *)q->buf + q->alloc_bytes == brk){
      uint add_bytes = new_bytes - q->alloc_bytes;
      if(sbrk((int)add_bytes) == SBRK_ERROR)
        return -1;
      if(q->head > 0){
        memcpy(&q->buf[old_cap], &q->buf[0],
               q->head * (uint)sizeof(struct ipc_request_msg));
      }
      q->cap = new_cap;
      q->alloc_bytes = new_bytes;
    } else {
      uint pad = (uint)((8ULL - ((uint64)brk & 7ULL)) & 7ULL);
      if(pad > 0 && sbrk((int)pad) == SBRK_ERROR)
        return -1;
      char *mem = sbrk((int)new_bytes);
      if(mem == SBRK_ERROR){
        if(pad > 0)
          (void)sbrk(-(int)pad);
        return -1;
      }
      struct ipc_request_msg *new_buf = (struct ipc_request_msg *)mem;
      for(uint i = 0; i < q->cnt; i++)
        new_buf[i] = q->buf[(q->head + i) % old_cap];
      q->buf = new_buf;
      q->cap = new_cap;
      q->head = 0;
      q->alloc_bytes = new_bytes;
    }
  }

  q->buf[(q->head + q->cnt) % q->cap] = *req;
  q->cnt++;
  return 0;
}

static inline int
req_queue_pop(struct req_queue *q, struct ipc_request_msg *out)
{
  if(q == 0 || q->cnt == 0 || q->buf == 0)
    return -1;
  if(out != 0)
    *out = q->buf[q->head];
  q->head = (q->head + 1U) % q->cap;
  q->cnt--;
  if(q->cnt == 0){
    q->head = 0;
    req_queue_try_shrink_empty(q);
  }
  return 0;
}

// Remove all queued requests sent by `pid` in-place while preserving FIFO
// order of remaining envelopes. Never allocates and never fails under OOM.
static inline uint
req_queue_drop_pid(struct req_queue *q, int pid)
{
  if(q == 0 || pid <= 0 || q->cnt == 0 || q->buf == 0)
    return 0;

  uint n = q->cnt;
  uint kept = 0;
  for(uint i = 0; i < n; i++){
    uint r_idx = (q->head + i) % q->cap;
    if(q->buf[r_idx].sender_pid != pid){
      uint w_idx = (q->head + kept) % q->cap;
      if(w_idx != r_idx)
        q->buf[w_idx] = q->buf[r_idx];
      kept++;
    }
  }

  uint dropped = n - kept;
  q->cnt = kept;
  if(q->cnt == 0){
    q->head = 0;
    req_queue_try_shrink_empty(q);
  } else if(q->cnt <= REQ_QUEUE_STATIC_CAP && q->buf != q->static_buf){
    char *brk = sbrk(0);
    if(brk != SBRK_ERROR && (char *)q->buf + q->alloc_bytes == brk){
      for(uint i = 0; i < q->cnt; i++)
        q->static_buf[i] = q->buf[(q->head + i) % q->cap];
      (void)sbrk(-(int)q->alloc_bytes);
      q->buf = q->static_buf;
      q->cap = REQ_QUEUE_STATIC_CAP;
      q->head = 0;
      q->alloc_bytes = 0;
    }
  }
  return dropped;
}

#endif // _USER_REQ_QUEUE_H_
