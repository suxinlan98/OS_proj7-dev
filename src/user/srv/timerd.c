// SPDX-License-Identifier: BSD-2-Clause
//
// User-space timer daemon (timerd, leaf topology tier 135):
// Multiplexes synchronous pause() and asynchronous TIMER_OP_SLEEP requests
// onto a single kernel SYS_timer_ctl deadline notification using an OOM-safe
// min-heap (32-slot static reserve + page-rounded dynamic sbrk growth that
// shrinks back to static storage once drained so idle RAM footprint stays 0).
//

#include "kernel/include/types.h"
#include "kernel/include/param.h"
#include "kernel/include/ipc.h"
#include "abi/timer_abi.h"
#include "user/lib/user.h"
#include "user/lib/ipc_loop.h"

// Static reserve avoids sbrk() in steady state; dynamic growth GC-sweeps
// dead sleepers every TIMER_HEAP_GC_TICKS ticks.
#define TIMER_HEAP_STATIC_CAP  32U
#define TIMER_HEAP_GROW_MIN    128U
#define TIMER_HEAP_PAGE_SZ     4096U
#define TIMER_HEAP_MAX_BYTES   0x40000000U
#define TIMER_HEAP_GC_TICKS    5ULL

struct timer_node {
  uint64 deadline;
  uint64 seq;
  uint64 rcvid;
};

static struct timer_node  static_buf[TIMER_HEAP_STATIC_CAP];
static struct timer_node *heap_buf = static_buf;
static uint               heap_cap = TIMER_HEAP_STATIC_CAP;
static uint               heap_cnt;
static uint               alloc_bytes;
static uint64             next_seq;
// Cached deadline armed in SYS_timer_ctl (or TIMER_DEADLINE_NONE).
static uint64             armed_deadline = TIMER_DEADLINE_NONE;
static struct ipc_loop    timer_loop;

// Earliest deadline first; FIFO tie-break via seq.
static inline int
node_less(const struct timer_node *a, const struct timer_node *b)
{
  if(a->deadline != b->deadline)
    return a->deadline < b->deadline;
  return a->seq < b->seq;
}

static void
heap_sift_up(uint idx)
{
  while(idx > 0){
    uint parent = (idx - 1U) / 2U;
    if(!node_less(&heap_buf[idx], &heap_buf[parent]))
      break;
    struct timer_node tmp = heap_buf[parent];
    heap_buf[parent] = heap_buf[idx];
    heap_buf[idx] = tmp;
    idx = parent;
  }
}

static void
heap_sift_down(uint idx)
{
  for(;;){
    uint left = idx * 2U + 1U;
    uint right = left + 1U;
    uint best = idx;
    if(left < heap_cnt && node_less(&heap_buf[left], &heap_buf[best]))
      best = left;
    if(right < heap_cnt && node_less(&heap_buf[right], &heap_buf[best]))
      best = right;
    if(best == idx)
      break;
    struct timer_node tmp = heap_buf[idx];
    heap_buf[idx] = heap_buf[best];
    heap_buf[best] = tmp;
    idx = best;
  }
}

// Shrinks dynamic pages once occupancy < 25% of static cap and buffer is at brk.
static void
heap_try_shrink(void)
{
  if(heap_buf == static_buf)
    return;
  if(heap_cnt == 0 || heap_cnt <= (TIMER_HEAP_STATIC_CAP / 4U)){
    char *brk = sbrk(0);
    if(brk != SBRK_ERROR && (char *)heap_buf + alloc_bytes == brk){
      for(uint i = 0; i < heap_cnt; i++)
        static_buf[i] = heap_buf[i];
      (void)sbrk(-(int)alloc_bytes);
      heap_buf = static_buf;
      heap_cap = TIMER_HEAP_STATIC_CAP;
      alloc_bytes = 0;
    }
  }
}

// Sweep killed/cancelled rcvid entries in-place via zero-length grant probe
// so long-deadline killed sleepers never pin dynamic heap pages.
static void
heap_gc_dead(void)
{
  uint kept = 0;
  for(uint i = 0; i < heap_cnt; i++){
    int rc = ipc_grant_copy(heap_buf[i].rcvid, 0, IPC_GRANT_TO_CALLER, 0, 0, 0);
    if(rc != EIPC_DEAD && rc != EIPC_INVAL)
      heap_buf[kept++] = heap_buf[i];
  }
  if(kept == heap_cnt)
    return;
  heap_cnt = kept;
  // Bottom-up Floyd heapify after GC compaction.
  if(heap_cnt > 1){
    for(int i = (int)(heap_cnt / 2U) - 1; i >= 0; i--)
      heap_sift_down((uint)i);
  }
  heap_try_shrink();
}

static int
heap_push(uint64 deadline, uint64 rcvid)
{
  if(heap_cnt == heap_cap)
    heap_gc_dead();

  if(heap_cnt == heap_cap){
    uint old_cap = heap_cap;
    uint min_cap = (old_cap <= TIMER_HEAP_STATIC_CAP) ? TIMER_HEAP_GROW_MIN : (old_cap * 2U);
    if(min_cap <= old_cap ||
       min_cap > (TIMER_HEAP_MAX_BYTES / (uint)sizeof(struct timer_node)))
      return -1;

    uint need_bytes = min_cap * (uint)sizeof(struct timer_node);
    if(need_bytes > TIMER_HEAP_MAX_BYTES - (TIMER_HEAP_PAGE_SZ - 1U))
      return -1;
    uint new_bytes = (need_bytes + TIMER_HEAP_PAGE_SZ - 1U) & ~(TIMER_HEAP_PAGE_SZ - 1U);
    uint new_cap = new_bytes / (uint)sizeof(struct timer_node);

    char *brk = sbrk(0);
    if(brk == SBRK_ERROR)
      return -1;

    // Extend in-place if buffer still abuts brk; else allocate and migrate.
    if(heap_buf != static_buf && (char *)heap_buf + alloc_bytes == brk){
      uint add_bytes = new_bytes - alloc_bytes;
      if(sbrk((int)add_bytes) == SBRK_ERROR)
        return -1;
      heap_cap = new_cap;
      alloc_bytes = new_bytes;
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
      struct timer_node *new_buf = (struct timer_node *)mem;
      for(uint i = 0; i < heap_cnt; i++)
        new_buf[i] = heap_buf[i];
      heap_buf = new_buf;
      heap_cap = new_cap;
      alloc_bytes = new_bytes;
    }
  }

  uint idx = heap_cnt++;
  heap_buf[idx].deadline = deadline;
  heap_buf[idx].seq = ++next_seq;
  heap_buf[idx].rcvid = rcvid;
  heap_sift_up(idx);
  return 0;
}

static int
heap_pop(struct timer_node *out)
{
  if(heap_cnt == 0)
    return -1;
  if(out != 0)
    *out = heap_buf[0];
  heap_cnt--;
  if(heap_cnt > 0){
    heap_buf[0] = heap_buf[heap_cnt];
    heap_sift_down(0);
  }
  heap_try_shrink();
  return 0;
}

// Clamps wakeup horizon to TIMER_HEAP_GC_TICKS while dynamically grown so
// cancelled long sleepers cannot pin sbrk pages indefinitely.
static void
arm_kernel_deadline(int recv_cap, uint64 now)
{
  if(heap_cnt == 0){
    if(armed_deadline != TIMER_DEADLINE_NONE){
      (void)timer_ctl(recv_cap, TIMER_NOTIFY_TICK, TIMER_DEADLINE_NONE);
      armed_deadline = TIMER_DEADLINE_NONE;
    }
    return;
  }

  uint64 want = heap_buf[0].deadline;
  if(heap_buf != static_buf && want > now && (want - now) > TIMER_HEAP_GC_TICKS)
    want = now + TIMER_HEAP_GC_TICKS;

  if(want == armed_deadline)
    return;

  long rc = timer_ctl(recv_cap, TIMER_NOTIFY_TICK, want);
  if(rc >= 0 && want > (uint64)rc)
    armed_deadline = want;
  else
    armed_deadline = TIMER_DEADLINE_NONE;
}

static void
handle_tick(int recv_cap)
{
  long now_rc = timer_ctl(recv_cap, TIMER_NOTIFY_TICK, TIMER_DEADLINE_NONE);
  if(now_rc < 0)
    return;
  uint64 now = (uint64)now_rc;
  armed_deadline = TIMER_DEADLINE_NONE;

  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));
  rep.status = 0;

  while(heap_cnt > 0 && heap_buf[0].deadline <= now){
    struct timer_node node;
    heap_pop(&node);
    ipc_loop_reply(&timer_loop, node.rcvid, &rep);
  }

  if(heap_buf != static_buf)
    heap_gc_dead();

  arm_kernel_deadline(recv_cap, now);
}

int
main(void)
{
  int recv_cap = ipc_cap_find(CAP_NAME_SELF);
  if(recv_cap < 0)
    exit(1);

  if(timer_ctl(recv_cap, TIMER_NOTIFY_TICK, TIMER_DEADLINE_NONE) < 0)
    exit(1);

  ipc_loop_init(&timer_loop, recv_cap);
  struct ipc_msg msg;
  while(ipc_loop_next(&timer_loop, &msg) == EIPC_OK){
    if(msg.type == IPC_MSG_NOTIFY){
      if(msg.notify & TIMER_NOTIFY_TICK)
        handle_tick(recv_cap);
      continue;
    }
    if(msg.type != IPC_MSG_REQUEST || msg.req.rcvid == 0)
      continue;

    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));

    switch(msg.req.tag){
    case TIMER_OP_PING:
      if(heap_buf != static_buf)
        heap_gc_dead();
      rep.status = 0;
      ipc_loop_reply(&timer_loop, msg.req.rcvid, &rep);
      break;

    case TIMER_OP_SLEEP: {
      uint64 delta = msg.req.data[0];
      if(delta == 0){
        rep.status = 0;
        ipc_loop_reply(&timer_loop, msg.req.rcvid, &rep);
        break;
      }

      long now_rc = timer_ctl(recv_cap, TIMER_NOTIFY_TICK, armed_deadline);
      if(now_rc < 0){
        rep.status = -1;
        ipc_loop_reply(&timer_loop, msg.req.rcvid, &rep);
        break;
      }
      uint64 now = (uint64)now_rc;
      if(armed_deadline != TIMER_DEADLINE_NONE && armed_deadline <= now)
        armed_deadline = TIMER_DEADLINE_NONE;

      // Clamp deadline below TIMER_DEADLINE_NONE (disarm sentinel) on overflow.
      uint64 max_dl = TIMER_DEADLINE_NONE - 1ULL;
      uint64 dl = (delta > max_dl - now) ? max_dl : (now + delta);
      if(heap_push(dl, msg.req.rcvid) < 0){
        rep.status = EIPC_NOSPACE;
        ipc_loop_reply(&timer_loop, msg.req.rcvid, &rep);
        break;
      }

      arm_kernel_deadline(recv_cap, now);
      break;
    }

    default:
      rep.status = EIPC_INVAL;
      ipc_loop_reply(&timer_loop, msg.req.rcvid, &rep);
      break;
    }
  }

  exit(1);
}
