// SPDX-License-Identifier: BSD-2-Clause
//
// Dynamic OOM-safe FIFO queue of struct ipc_request_msg envelopes for
// single-threaded user-space servers (procd, vfsd, etc.).
//
// Holds value-copied deferred request/rcvid envelopes only (never kernel IPC
// object pointers). An inline 16-slot static reserve guarantees progress under
// zero-free-page OOM conditions without heap allocation; bursts beyond 16 items
// chain 4 KiB pages from upage_alloc() (46 FIFO slots per page) and release
// drained pages via upage_free() so interleaved vfiles/pipes/req_queue growth
// never strands interior pages below brk.
//

#ifndef _USER_REQ_QUEUE_H_
#define _USER_REQ_QUEUE_H_

#include "kernel/include/types.h"
#include "kernel/include/ipc.h"
#include "user/lib/upage.h"

#define REQ_QUEUE_STATIC_CAP  16U
#define REQ_QUEUE_PAGE_HDR_SZ 16U
#define REQ_QUEUE_PAGE_SLOTS  ((UPAGE_SIZE - REQ_QUEUE_PAGE_HDR_SZ) / (uint)sizeof(struct ipc_request_msg))
#define REQ_QUEUE_MAX_BYTES   0x40000000U

struct req_queue_page {
  struct req_queue_page *next;
  uint32                 head;
  uint32                 cnt;
  struct ipc_request_msg slots[REQ_QUEUE_PAGE_SLOTS];
};

_Static_assert(REQ_QUEUE_STATIC_CAP > 0, "REQ_QUEUE_STATIC_CAP must be positive");
_Static_assert(REQ_QUEUE_PAGE_SLOTS == 46U, "REQ_QUEUE_PAGE_SLOTS must be 46");
_Static_assert(sizeof(struct req_queue_page) <= UPAGE_SIZE,
               "req_queue_page must fit in one 4 KiB page");

// Hybrid FIFO: static_buf serves front; overflow spills to 4 KiB pages.
struct req_queue {
  struct req_queue_page *p_head;
  struct req_queue_page *p_tail;
  uint                   s_head;
  uint                   s_cnt;
  uint                   cnt;
  struct ipc_request_msg static_buf[REQ_QUEUE_STATIC_CAP];
};

static inline void
req_queue_init(struct req_queue *q)
{
  if(q == 0)
    return;
  q->p_head = 0;
  q->p_tail = 0;
  q->s_head = 0;
  q->s_cnt = 0;
  q->cnt = 0;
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

// Uses static_buf only when no dynamic pages exist to preserve FIFO order.
static inline int
req_queue_push(struct req_queue *q, const struct ipc_request_msg *req)
{
  if(q == 0 || req == 0)
    return -1;

  if(q->p_head == 0 && q->s_cnt < REQ_QUEUE_STATIC_CAP){
    q->static_buf[(q->s_head + q->s_cnt) % REQ_QUEUE_STATIC_CAP] = *req;
    q->s_cnt++;
    q->cnt++;
    return 0;
  }

  if(q->p_tail != 0 && q->p_tail->cnt < REQ_QUEUE_PAGE_SLOTS){
    uint idx = (q->p_tail->head + q->p_tail->cnt) % REQ_QUEUE_PAGE_SLOTS;
    q->p_tail->slots[idx] = *req;
    q->p_tail->cnt++;
    q->cnt++;
    return 0;
  }

  if(q->cnt >= (REQ_QUEUE_MAX_BYTES / (uint)sizeof(struct ipc_request_msg)))
    return -1;

  struct req_queue_page *pg = (struct req_queue_page *)upage_alloc();
  if(pg == 0)
    return -1;
  pg->next = 0;
  pg->head = 0;
  pg->cnt = 1U;
  pg->slots[0] = *req;
  if(q->p_tail != 0)
    q->p_tail->next = pg;
  else
    q->p_head = pg;
  q->p_tail = pg;
  q->cnt++;
  return 0;
}

// Drains static_buf first and frees empty overflow pages immediately.
static inline int
req_queue_pop(struct req_queue *q, struct ipc_request_msg *out)
{
  if(q == 0 || q->cnt == 0)
    return -1;

  if(q->s_cnt > 0){
    if(out != 0)
      *out = q->static_buf[q->s_head];
    q->s_head = (q->s_head + 1U) % REQ_QUEUE_STATIC_CAP;
    q->s_cnt--;
    if(q->s_cnt == 0)
      q->s_head = 0;
    q->cnt--;
    return 0;
  }

  struct req_queue_page *pg = q->p_head;
  if(pg == 0)
    return -1;
  if(out != 0)
    *out = pg->slots[pg->head];
  pg->head = (pg->head + 1U) % REQ_QUEUE_PAGE_SLOTS;
  pg->cnt--;
  q->cnt--;
  if(pg->cnt == 0){
    q->p_head = pg->next;
    if(q->p_head == 0)
      q->p_tail = 0;
    upage_free(pg);
  }
  return 0;
}

// Remove all queued requests sent by `pid` in-place while preserving FIFO
// order of remaining envelopes and releasing any drained dynamic 4 KiB pages.
// Never allocates and never fails under OOM.
static inline uint
req_queue_drop_pid(struct req_queue *q, int pid)
{
  if(q == 0 || pid <= 0 || q->cnt == 0)
    return 0;

  uint old_cnt = q->cnt;

  uint kept_s = 0;
  for(uint i = 0; i < q->s_cnt; i++){
    uint r_idx = (q->s_head + i) % REQ_QUEUE_STATIC_CAP;
    if(q->static_buf[r_idx].sender_pid != pid){
      uint w_idx = (q->s_head + kept_s) % REQ_QUEUE_STATIC_CAP;
      if(w_idx != r_idx)
        q->static_buf[w_idx] = q->static_buf[r_idx];
      kept_s++;
    }
  }
  q->s_cnt = kept_s;
  if(q->s_cnt == 0)
    q->s_head = 0;

  // Compact surviving entries forward, refilling static_buf so trailing pages free.
  struct req_queue_page *wp = q->p_head;
  uint wp_cnt = 0;
  for(struct req_queue_page *rp = q->p_head; rp != 0; rp = rp->next){
    uint rp_head = rp->head;
    uint rp_cnt = rp->cnt;
    for(uint i = 0; i < rp_cnt; i++){
      struct ipc_request_msg msg = rp->slots[(rp_head + i) % REQ_QUEUE_PAGE_SLOTS];
      if(msg.sender_pid == pid)
        continue;
      if(q->s_cnt < REQ_QUEUE_STATIC_CAP){
        q->static_buf[(q->s_head + q->s_cnt) % REQ_QUEUE_STATIC_CAP] = msg;
        q->s_cnt++;
      } else {
        if(wp_cnt == REQ_QUEUE_PAGE_SLOTS){
          wp->cnt = REQ_QUEUE_PAGE_SLOTS;
          wp = wp->next;
          wp_cnt = 0;
        }
        uint w_idx = (wp->head + wp_cnt) % REQ_QUEUE_PAGE_SLOTS;
        wp->slots[w_idx] = msg;
        wp_cnt++;
      }
    }
  }

  struct req_queue_page *free_head = 0;
  if(wp_cnt == 0){
    free_head = q->p_head;
    q->p_head = 0;
    q->p_tail = 0;
  } else {
    wp->cnt = wp_cnt;
    free_head = wp->next;
    wp->next = 0;
    q->p_tail = wp;
  }

  while(free_head != 0){
    struct req_queue_page *nxt = free_head->next;
    upage_free(free_head);
    free_head = nxt;
  }

  uint dyn_kept = 0;
  for(struct req_queue_page *p = q->p_head; p != 0; p = p->next)
    dyn_kept += p->cnt;
  q->cnt = q->s_cnt + dyn_kept;
  return old_cnt - q->cnt;
}

#endif // _USER_REQ_QUEUE_H_
