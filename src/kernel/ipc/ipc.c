#include "types.h"
#include "param.h"
#include "riscv.h"
#include "spinlock.h"
#include "kpool.h"
#include "proc.h"
#include "syscall.h"
#include "defs.h"

#define READ_ONCE(x) (*(const volatile __typeof__(x) *)&(x))

//
// Microkernel-oriented pure IPC subsystem for xv6-riscv.
//
// Contains ONLY software IPC primitives (endpoints, capabilities, synchronous
// rendezvous send/recv, multi-slot deferred RPC call/reply via rcvid, and
// asynchronous notification bitmasks). Hardware interrupt routing and PLIC
// control live separately in irq.c and plic.c.
//
// Lock ordering hierarchy within IPC:
//   1. ep->lock          (per-endpoint spinlock; NEVER hold two endpoint locks
//                         simultaneously; irq_lock / pm_lock / timer_lock may
//                         wrap ep->lock)
//   2. async_lock        (global dynamic page-chunked AsyncCall pool spinlock)
//   3. p->lock           (per-process spinlock; when locking two procs,
//                         lock_two_procs() always locks lower address first)
//   4. ep_pool_lock      (leaf endpoint chunk-pool & mem_pins spinlock; never
//                         acquires any other lock while held)
//   5. p->mm_lock        (never acquired while holding ep/async/proc/ep_pool locks)
//
// Physical page allocator rule:
//   NEVER call kalloc() or kfree() while holding ep->lock, async_lock,
//   ep_pool_lock, or p->lock. Dynamic 4 KiB chunk pages are allocated outside
//   locks before installation and detached when chunk_used[c] == 0 (c >= 1)
//   to be kfree()d strictly after all spinlocks are released.
//

enum {
  CAP_BIT_R       = 0,
  CAP_BIT_W       = 1,
  CAP_BIT_GRANT_R = 2,
  CAP_BIT_GRANT_W = 3,
  CAP_BIT_N       = 4,
  NCAP_RIGHTS     = 5,
};

_Static_assert((1U << CAP_BIT_R) == CAP_R, "CAP_BIT_R mismatch");
_Static_assert((1U << CAP_BIT_W) == CAP_W, "CAP_BIT_W mismatch");
_Static_assert((1U << CAP_BIT_GRANT_R) == CAP_GRANT_R, "CAP_BIT_GRANT_R mismatch");
_Static_assert((1U << CAP_BIT_GRANT_W) == CAP_GRANT_W, "CAP_BIT_GRANT_W mismatch");
_Static_assert((1U << CAP_BIT_N) == CAP_N, "CAP_BIT_N mismatch");
_Static_assert(CAP_ALL == ((1U << NCAP_RIGHTS) - 1U), "CAP_ALL mismatch");

// Unified sendq node: is_async == 0 -> struct proc *, 1 -> ipc_async_slot *.
struct ipc_sq_node {
  struct ipc_sq_node *next;
  int is_async;
  void *obj;
};

// Under async_lock: FREE -> PREPARING -> QUEUED -> IN_SERVICE -> COMPLETING
// -> COMPLETED -> REAPING -> FREE. Cancellation detours QUEUED or idle
// IN_SERVICE through DETACHING -> REAPING once grant_in_use == 0.
enum async_state {
  ASYNC_FREE = 0,
  ASYNC_PREPARING,
  ASYNC_QUEUED,
  ASYNC_IN_SERVICE,
  ASYNC_COMPLETING,
  ASYNC_COMPLETED,
  ASYNC_DETACHING,
  ASYNC_REAPING,
};

// Holds pinned target_ep/reply_ep refs and reply_ep_epoch until reap/cancel.
struct ipc_async_slot {
  enum async_state state;
  int cancelled;
  struct proc *caller;
  struct ipc_endpoint *target_ep;
  struct ipc_endpoint *reply_ep;
  uint64 reply_ep_epoch;
  struct proc *replier;
  uint64 caller_gen;
  uint64 cookie;
  struct ipc_grant grants[NIPC_GRANTS];
  int ngrants;
  int grant_in_use;
  struct ipc_request_msg req_buf;
  struct ipc_reply_msg reply_buf;
  int ipc_ret;
  int aidx;
  struct ipc_sq_node sq_node;
  struct ipc_async_slot *comp_next;
};

// Single active CAP_R receiver (receiver_epoch); has_caps/mem_pins decouple free.
struct ipc_endpoint {
  struct spinlock lock;
  int pool_id;                      // Global slot ID in ep_kpool
  int has_caps;                     // Non-zero while refcnt > 0 (ep_pool_lock)
  int mem_pins;                     // Active pointer pins: close + async slots (ep_pool_lock)
  uint64 receiver_epoch;            // Monotonic receiver incarnation ID (0 when no CAP_R exists)
  struct proc *receiver;            // Sole process holding CAP_R (0 when none)
  struct proc *recv_waiter;         // Single BLOCKED_RECV waiter (0 if not blocked in recv)
  int recv_events_only;             // Non-zero when recv_waiter filters for events only
  int refcnt;                       // Total capability slots referencing this endpoint
  int cap_refs[NCAP_RIGHTS];        // Per-right capability slot counts indexed by CAP_BIT_*
  int ksources_refs;                // Kernel input sources attached to current receiver_epoch
  int async_inflight_refs;          // In-flight AsyncCall slots targeting current receiver_epoch
  int compq_cnt;                    // Queued completed AsyncCall items on compq (>= 0)
  struct ipc_sq_node *sendq_head;   // FIFO queue of sync procs & async call slots
  struct ipc_sq_node *sendq_tail;
  struct ipc_async_slot *compq_head;// FIFO queue of completed AsyncCall items
  struct ipc_async_slot *compq_tail;
  uint64 notify_pending;            // Asynchronous 64-bit notification bitmask
};

#define EP_SLOTS_PER_CHUNK \
  KPOOL_SLOTS_PER_PAGE(sizeof(struct ipc_endpoint))
#define NIPC_EP_CHUNKS \
  KPOOL_MAX_CHUNKS(NIPC_EP_MAX, NIPC_EP_STATIC, sizeof(struct ipc_endpoint))
#define NIPC_EP_TOTAL_SLOTS \
  KPOOL_TOTAL_SLOTS(NIPC_EP_MAX, NIPC_EP_STATIC, sizeof(struct ipc_endpoint))

_Static_assert(NIPC_EP_STATIC <= KPOOL_MAX_SLOTS_PER_CHUNK, "NIPC_EP_STATIC > 64");
_Static_assert(NIPC_EP_SVC_RSV < NIPC_EP_STATIC, "invalid NIPC_EP_SVC_RSV");
_Static_assert(EP_SLOTS_PER_CHUNK >= 1, "ipc_endpoint exceeds PGSIZE");
_Static_assert(NIPC_EP_TOTAL_SLOTS >= NIPC_EP_MAX, "ep chunks below NIPC_EP_MAX");

#define ASYNC_SLOTS_PER_CHUNK \
  KPOOL_SLOTS_PER_PAGE(sizeof(struct ipc_async_slot))
#define NIPC_ASYNC_CHUNKS \
  KPOOL_MAX_CHUNKS(NIPC_ASYNC_MAX, NIPC_ASYNC_STATIC, sizeof(struct ipc_async_slot))
#define NIPC_ASYNC_TOTAL_SLOTS \
  KPOOL_TOTAL_SLOTS(NIPC_ASYNC_MAX, NIPC_ASYNC_STATIC, sizeof(struct ipc_async_slot))

_Static_assert(NIPC_ASYNC_STATIC <= KPOOL_MAX_SLOTS_PER_CHUNK, "NIPC_ASYNC_STATIC > 64");
_Static_assert(NIPC_ASYNC_SVC_RSV < NIPC_ASYNC_STATIC, "invalid NIPC_ASYNC_SVC_RSV");
_Static_assert(ASYNC_SLOTS_PER_CHUNK >= 1, "ipc_async_slot exceeds PGSIZE");
_Static_assert(NIPC_ASYNC_TOTAL_SLOTS >= NIPC_ASYNC_MAX, "async chunks below NIPC_ASYNC_MAX");

static struct spinlock ep_pool_lock;
static struct kpool ep_kpool;
static struct ipc_endpoint ep_static_chunk[NIPC_EP_STATIC];
static void *ep_chunks[NIPC_EP_CHUNKS];
static uint64 ep_used_mask[NIPC_EP_CHUNKS];
static uint64 next_receiver_epoch;

static struct spinlock async_lock;
static struct kpool async_kpool;
static struct ipc_async_slot async_static_chunk[NIPC_ASYNC_STATIC];
static void *async_chunks[NIPC_ASYNC_CHUNKS];
static uint64 async_used_mask[NIPC_ASYNC_CHUNKS];
static int proc_async_cnt[NPROC];
static struct proc *async_drain_waiter[NPROC];
static struct ipc_sq_node proc_sq_nodes[NPROC];

// Skips 0 on wraparound so 0 never matches a live receiver epoch.
static uint64
alloc_receiver_epoch(void)
{
  uint64 e = __atomic_add_fetch(&next_receiver_epoch, 1, __ATOMIC_RELAXED);
  if(e == 0)
    e = __atomic_add_fetch(&next_receiver_epoch, 1, __ATOMIC_RELAXED);
  return e;
}

// Lock two distinct processes in deterministic address order.
static void
lock_two_procs(struct proc *a, struct proc *b)
{
  if(a == b)
    panic("lock_two_procs: same proc");
  if(a < b){
    acquire(&a->lock);
    acquire(&b->lock);
  } else {
    acquire(&b->lock);
    acquire(&a->lock);
  }
}

static void
unlock_two_procs(struct proc *a, struct proc *b)
{
  if(a < b){
    release(&b->lock);
    release(&a->lock);
  } else {
    release(&a->lock);
    release(&b->lock);
  }
}

// Queue helpers (caller must hold ep->lock)
static void
sendq_push_node(struct ipc_endpoint *ep, struct ipc_sq_node *node)
{
  node->next = 0;
  if(ep->sendq_tail)
    ep->sendq_tail->next = node;
  else
    ep->sendq_head = node;
  ep->sendq_tail = node;
}

static void
sendq_push(struct ipc_endpoint *ep, struct proc *p)
{
  struct ipc_sq_node *node = &proc_sq_nodes[p->slot];
  node->is_async = 0;
  node->obj = p;
  sendq_push_node(ep, node);
}

static void
sendq_push_async(struct ipc_endpoint *ep, struct ipc_async_slot *slot)
{
  slot->sq_node.is_async = 1;
  slot->sq_node.obj = slot;
  sendq_push_node(ep, &slot->sq_node);
}

static struct ipc_sq_node *
sendq_pop(struct ipc_endpoint *ep)
{
  struct ipc_sq_node *node = ep->sendq_head;
  if(node){
    ep->sendq_head = node->next;
    if(ep->sendq_head == 0)
      ep->sendq_tail = 0;
    node->next = 0;
  }
  return node;
}

static int
sendq_remove_node(struct ipc_endpoint *ep, struct ipc_sq_node *target)
{
  struct ipc_sq_node *prev = 0;
  for(struct ipc_sq_node *cur = ep->sendq_head; cur != 0; prev = cur, cur = cur->next){
    if(cur == target){
      if(prev)
        prev->next = cur->next;
      else
        ep->sendq_head = cur->next;
      if(ep->sendq_tail == cur)
        ep->sendq_tail = prev;
      cur->next = 0;
      return 1;
    }
  }
  return 0;
}

static int
sendq_remove(struct ipc_endpoint *ep, struct proc *target)
{
  return sendq_remove_node(ep, &proc_sq_nodes[target->slot]);
}

// compq helpers require ep->lock and async_lock.
static void
compq_push_locked(struct ipc_endpoint *ep, struct ipc_async_slot *s)
{
  if(ep->compq_cnt < 0)
    panic("compq_push_locked: count");
  s->comp_next = 0;
  if(ep->compq_tail)
    ep->compq_tail->comp_next = s;
  else
    ep->compq_head = s;
  ep->compq_tail = s;
  ep->compq_cnt++;
}

static struct ipc_async_slot *
compq_pop_locked(struct ipc_endpoint *ep)
{
  struct ipc_async_slot *s = ep->compq_head;
  if(s){
    if(ep->compq_cnt <= 0)
      panic("compq_pop_locked: count");
    ep->compq_head = s->comp_next;
    if(ep->compq_head == 0)
      ep->compq_tail = 0;
    s->comp_next = 0;
    ep->compq_cnt--;
    if((ep->compq_head == 0) != (ep->compq_cnt == 0))
      panic("compq_pop_locked: invariant");
  }
  return s;
}

static int
compq_remove_locked(struct ipc_endpoint *ep, struct ipc_async_slot *target)
{
  struct ipc_async_slot *prev = 0;
  for(struct ipc_async_slot *cur = ep->compq_head; cur != 0; prev = cur, cur = cur->comp_next){
    if(cur == target){
      if(ep->compq_cnt <= 0)
        panic("compq_remove_locked: count");
      if(prev)
        prev->comp_next = cur->comp_next;
      else
        ep->compq_head = cur->comp_next;
      if(ep->compq_tail == cur)
        ep->compq_tail = prev;
      cur->comp_next = 0;
      ep->compq_cnt--;
      if((ep->compq_head == 0) != (ep->compq_cnt == 0))
        panic("compq_remove_locked: invariant");
      return 1;
    }
  }
  return 0;
}

static struct proc *
take_recv_waiter_locked(struct ipc_endpoint *ep)
{
  struct proc *r = ep->recv_waiter;
  ep->recv_waiter = 0;
  ep->recv_events_only = 0;
  return r;
}

static void
ep_kpool_init_slot(void *obj, int id)
{
  struct ipc_endpoint *ep = (struct ipc_endpoint *)obj;
  initlock(&ep->lock, "ipc_ep");
  ep->pool_id = id;
}

static void
async_kpool_init_slot(void *obj, int id)
{
  struct ipc_async_slot *s = (struct ipc_async_slot *)obj;
  s->aidx = id;
}

void
ipcinit(void)
{
  next_receiver_epoch = 0;
  initlock(&ep_pool_lock, "ipc_ep_pool");
  kpool_init(&ep_kpool, sizeof(struct ipc_endpoint),
             ep_static_chunk, NIPC_EP_STATIC, NIPC_EP_SVC_RSV,
             ep_chunks, ep_used_mask, NIPC_EP_CHUNKS,
             ep_kpool_init_slot);

  initlock(&async_lock, "ipc_async");
  kpool_init(&async_kpool, sizeof(struct ipc_async_slot),
             async_static_chunk, NIPC_ASYNC_STATIC, NIPC_ASYNC_SVC_RSV,
             async_chunks, async_used_mask, NIPC_ASYNC_CHUNKS,
             async_kpool_init_slot);

  memset(proc_async_cnt, 0, sizeof(proc_async_cnt));
  memset(async_drain_waiter, 0, sizeof(async_drain_waiter));
  memset(proc_sq_nodes, 0, sizeof(proc_sq_nodes));
}

// OOM reserve is restricted to PID 1 and tiered core services.
static inline int
proc_has_ipc_oom_reserve(struct proc *self)
{
  return self != 0 &&
         (self->pid == 1 || READ_ONCE(self->topo_tier) >= PROC_TIER_SVC_MIN);
}

// Keep ep and its dynamic chunk page allocated across post-unlock teardown.
static void
ep_pin(struct ipc_endpoint *ep)
{
  if(ep == 0)
    panic("ep_pin: null");
  acquire(&ep_pool_lock);
  if(kpool_get_locked(&ep_kpool, ep->pool_id) != ep || ep->mem_pins < 0)
    panic("ep_pin: unallocated");
  ep->mem_pins++;
  release(&ep_pool_lock);
}

// Drop one endpoint memory pin (and optionally record final capability drop).
// Caller MUST NOT hold ep->lock, async_lock, ep_pool_lock, or p->lock.
static void
ep_unpin_ex(struct ipc_endpoint *ep, int dropped_last_cap)
{
  if(ep == 0)
    panic("ep_unpin: null");

  void *free_page = 0;
  acquire(&ep_pool_lock);
  if(kpool_get_locked(&ep_kpool, ep->pool_id) != ep || ep->mem_pins <= 0)
    panic("ep_unpin: state");
  if(dropped_last_cap){
    if(!ep->has_caps)
      panic("ep_unpin: duplicate last cap");
    ep->has_caps = 0;
  }
  ep->mem_pins--;
  if(!ep->has_caps && ep->mem_pins == 0)
    free_page = kpool_free_locked(&ep_kpool, ep->pool_id);
  release(&ep_pool_lock);

  if(free_page != 0)
    kfree(free_page);
}

static inline void
ep_unpin(struct ipc_endpoint *ep)
{
  ep_unpin_ex(ep, 0);
}

// Return non-zero if any current data-plane sender/notifier (CAP_W / CAP_N),
// control-plane producer-minting authority (CAP_GRANT_W), epoch-attached
// kernel source, or pending AsyncCall completion exists on ep.
// Caller must hold ep->lock.
static int
ep_has_potential_producers_locked(const struct ipc_endpoint *ep)
{
  return ep->cap_refs[CAP_BIT_W] > 0 ||
         ep->cap_refs[CAP_BIT_N] > 0 ||
         ep->cap_refs[CAP_BIT_GRANT_W] > 0 ||
         ep->ksources_refs > 0 ||
         ep->async_inflight_refs > 0 ||
         ep->compq_head != 0;
}

// Return non-zero if any current or future event source (CAP_N, CAP_GRANT_W,
// epoch-attached kernel source, or in-flight/completed AsyncCall) can wake an
// IPC_RECV_EVENTS_ONLY receiver on ep. Caller must hold ep->lock.
static int
ep_has_potential_events_locked(const struct ipc_endpoint *ep)
{
  return ep->cap_refs[CAP_BIT_N] > 0 ||
         ep->cap_refs[CAP_BIT_GRANT_W] > 0 ||
         ep->ksources_refs > 0 ||
         ep->async_inflight_refs > 0 ||
         ep->compq_head != 0;
}

// Account for one newly installed capability slot holding `rights` on `ep`.
// Caller must hold ep->lock and, when `rights & CAP_R`, must have already
// verified `ep->receiver == 0` and bound `ep->receiver`.
static void
ep_hold_caps_locked(struct ipc_endpoint *ep, uint32 rights)
{
  if(rights == 0 || (rights & ~CAP_ALL) != 0)
    panic("ep_hold_caps_locked: invalid rights");
  if(ep->refcnt < 0)
    panic("ep_hold_caps_locked: refcnt underflow");
  if(ep->refcnt == 0){
    for(int b = 0; b < NCAP_RIGHTS; b++){
      if(ep->cap_refs[b] != 0)
        panic("ep_hold_caps_locked: stale cap_refs");
    }
  }

  ep->refcnt++;
  for(int b = 0; b < NCAP_RIGHTS; b++){
    if(rights & (1U << b)){
      if(ep->cap_refs[b] < 0)
        panic("ep_hold_caps_locked: cap_refs underflow");
      ep->cap_refs[b]++;
    }
  }

  if(ep->cap_refs[CAP_BIT_R] < 0 || ep->cap_refs[CAP_BIT_R] > 1 ||
     (ep->cap_refs[CAP_BIT_R] == 1) != (ep->receiver != 0))
    panic("ep_hold_caps_locked: CAP_R invariant");
}

// Account for closing one capability slot holding `rights` on `ep`.
// Caller must hold ep->lock and, when `rights & CAP_R`, must have already
// cleared `ep->receiver` and detached epoch-bound `ep->ksources_refs`.
static void
ep_drop_caps_locked(struct ipc_endpoint *ep, uint32 rights)
{
  if(rights == 0 || (rights & ~CAP_ALL) != 0)
    panic("ep_drop_caps_locked: invalid rights");

  for(int b = 0; b < NCAP_RIGHTS; b++){
    if(rights & (1U << b)){
      if(ep->cap_refs[b] <= 0)
        panic("ep_drop_caps_locked: cap_refs underflow");
      ep->cap_refs[b]--;
    }
  }

  if(ep->refcnt <= 0)
    panic("ep_drop_caps_locked: refcnt underflow");
  ep->refcnt--;

  if(ep->cap_refs[CAP_BIT_R] < 0 || ep->cap_refs[CAP_BIT_R] > 1 ||
     (ep->cap_refs[CAP_BIT_R] == 1) != (ep->receiver != 0))
    panic("ep_drop_caps_locked: CAP_R invariant");

  if(ep->refcnt == 0){
    for(int b = 0; b < NCAP_RIGHTS; b++){
      if(ep->cap_refs[b] != 0)
        panic("ep_drop_caps_locked: refcnt invariant");
    }
    if(ep->receiver != 0 || ep->ksources_refs != 0 ||
       ep->async_inflight_refs != 0 || ep->compq_cnt != 0 ||
       ep->compq_head != 0)
      panic("ep_drop_caps_locked: refcnt invariant");
  }
}

// Allocate a free capability slot in p (caller is p itself or holds lock_two_procs).
static int
alloc_cap_slot(struct proc *p)
{
  for(int i = 0; i < NOIPC; i++){
    if(!p->ipc_caps[i].used)
      return i;
  }
  return -1;
}

// Validate capability index and required rights for process p.
static int
lookup_cap(struct proc *p, int cap, uint32 req_rights,
           struct ipc_endpoint **ep_out, uint64 *badge_out)
{
  if(cap < 0 || cap >= NOIPC)
    return EIPC_INVAL;
  if(!p->ipc_caps[cap].used || p->ipc_caps[cap].ep == 0)
    return EIPC_INVAL;
  if((p->ipc_caps[cap].rights & req_rights) != req_rights)
    return EIPC_PERM;

  if(ep_out)
    *ep_out = p->ipc_caps[cap].ep;
  if(badge_out)
    *badge_out = p->ipc_caps[cap].badge;
  return EIPC_OK;
}

// rcvid layout: [63:12] caller_gen | [11:1] slot/aidx | [0] async flag.
#define IPC_RCVID_ASYNC_BIT 1ULL
#define IPC_RCVID_IDX_SHIFT 1
#define IPC_RCVID_IDX_BITS  11
#define IPC_RCVID_IDX_MASK  ((1ULL << IPC_RCVID_IDX_BITS) - 1)
#define IPC_RCVID_GEN_SHIFT (IPC_RCVID_IDX_SHIFT + IPC_RCVID_IDX_BITS)
#define IPC_RCVID_GEN_MASK  ((1ULL << (64 - IPC_RCVID_GEN_SHIFT)) - 1)

_Static_assert(NPROC <= (1 << IPC_RCVID_IDX_BITS), "NPROC exceeds IPC_RCVID_IDX_BITS");
_Static_assert(NIPC_ASYNC_TOTAL_SLOTS <= (1 << IPC_RCVID_IDX_BITS),
               "NIPC_ASYNC_TOTAL_SLOTS exceeds IPC_RCVID_IDX_BITS");

// Resolve global AsyncCall slot index `aidx` strictly while holding async_lock.
// Returns 0 if `aidx` is out of range, free, or its dynamic chunk is unallocated.
static struct ipc_async_slot *
async_slot_by_idx_locked(int aidx)
{
  if(!holding(&async_lock))
    panic("async_slot_by_idx_locked: lock");
  return (struct ipc_async_slot *)kpool_get_locked(&async_kpool, aidx);
}

// Decode rcvid without returning any raw async slot pointer outside async_lock.
static int
decode_rcvid(uint64 rcvid, int *is_async_out, struct proc **caller_out,
             int *aidx_out, uint64 *gen_out)
{
  if(rcvid == 0)
    return EIPC_INVAL;
  int is_async = (int)(rcvid & IPC_RCVID_ASYNC_BIT);
  int idx = (int)((rcvid >> IPC_RCVID_IDX_SHIFT) & IPC_RCVID_IDX_MASK);
  uint64 gen = rcvid >> IPC_RCVID_GEN_SHIFT;
  if(gen == 0)
    return EIPC_INVAL;

  if(is_async){
    if(idx < 0 || idx >= (int)NIPC_ASYNC_TOTAL_SLOTS)
      return EIPC_INVAL;
    if(aidx_out)
      *aidx_out = idx;
    if(caller_out)
      *caller_out = 0;
  } else {
    if(idx < 0 || idx >= NPROC)
      return EIPC_INVAL;
    if(caller_out)
      *caller_out = &proc[idx];
    if(aidx_out)
      *aidx_out = -1;
  }
  if(is_async_out)
    *is_async_out = is_async;
  if(gen_out)
    *gen_out = gen;
  return EIPC_OK;
}

// Bind sync caller to server srv for a pending reply and mint an ABA-safe rcvid.
// Caller must hold both srv->lock and caller->lock.
static uint64
bind_reply_caller_locked(struct proc *srv, struct proc *caller)
{
  uint64 gen = (++srv->ipc_reply_gen) & IPC_RCVID_GEN_MASK;
  if(gen == 0)
    gen = (++srv->ipc_reply_gen) & IPC_RCVID_GEN_MASK;

  int cidx = (int)(caller - proc);
  caller->ipc_replier = srv;
  caller->ipc_caller_gen = gen;
  return (gen << IPC_RCVID_GEN_SHIFT) | ((uint64)cidx << IPC_RCVID_IDX_SHIFT);
}

// Bind an AsyncCall slot to server srv and mint an ABA-safe async rcvid.
// Caller must hold async_lock and srv->lock.
static uint64
bind_reply_async_locked(struct proc *srv, struct ipc_async_slot *slot)
{
  uint64 gen = (++srv->ipc_reply_gen) & IPC_RCVID_GEN_MASK;
  if(gen == 0)
    gen = (++srv->ipc_reply_gen) & IPC_RCVID_GEN_MASK;

  int aidx = slot->aidx;
  if(aidx < 0 || aidx >= (int)NIPC_ASYNC_TOTAL_SLOTS)
    panic("bind_reply_async_locked: bad aidx");
  slot->state = ASYNC_IN_SERVICE;
  slot->replier = srv;
  slot->caller_gen = gen;
  return (gen << IPC_RCVID_GEN_SHIFT) | ((uint64)aidx << IPC_RCVID_IDX_SHIFT) | IPC_RCVID_ASYNC_BIT;
}

// Free an AsyncCall slot and decrement its caller's quota under async_lock.
// If its dynamic chunk (c >= 1) becomes empty, detaches the page into *free_page_out
// so the caller kfree()s it after releasing all spinlocks.
static void
async_free_slot_locked(struct ipc_async_slot *s, void **free_page_out)
{
  if(free_page_out)
    *free_page_out = 0;
  struct proc *caller = s->caller;
  if(caller != 0){
    if(proc_async_cnt[caller->slot] <= 0)
      panic("async_free_slot_locked: quota underflow");
    proc_async_cnt[caller->slot]--;
  }
  int saved_aidx = s->aidx;
  memset(s, 0, sizeof(*s));
  s->aidx = saved_aidx;
  s->state = ASYNC_FREE;
  void *free_page = kpool_free_locked(&async_kpool, saved_aidx);
  if(free_page != 0){
    if(free_page_out == 0)
      panic("async_free_slot_locked: lost dynamic page");
    *free_page_out = free_page;
  }
}

// Wake waiter sleeping in cancel_caller_async_slots() waiting for drain.
// Caller must hold async_lock (preserves async_lock -> p->lock order).
static int
async_wake_drain_locked(struct proc *caller)
{
  if(caller == 0)
    return 0;
  struct proc *w = async_drain_waiter[caller->slot];
  if(w == 0)
    return 0;
  int woke = 0;
  acquire(&w->lock);
  if(w->state == SLEEPING && w->chan == &caller->ipc_grant_in_use){
    w->state = RUNNABLE;
    woke = 1;
  }
  release(&w->lock);
  return woke;
}

// Finalize freeing a detached list of ASYNC_REAPING slots with NO spinlocks held:
// wakes any drain waiter, kfree()s detached dynamic chunk pages, and unpins
// target_ep and reply_ep outside all locks.
static void
async_free_reap_list(struct ipc_async_slot *head)
{
  while(head != 0){
    struct ipc_async_slot *s = head;
    head = s->comp_next;
    s->comp_next = 0;

    struct ipc_endpoint *t_ep = s->target_ep;
    struct ipc_endpoint *r_ep = s->reply_ep;
    void *free_page = 0;
    int woke = 0;

    acquire(&async_lock);
    if(s->state != ASYNC_REAPING)
      panic("async_free_reap_list: state");
    if(s->cancelled)
      woke = async_wake_drain_locked(s->caller);
    async_free_slot_locked(s, &free_page);
    release(&async_lock);

    if(woke)
      wakeup_one_idle_cpu();
    if(free_page != 0)
      kfree(free_page);
    if(t_ep != 0)
      ep_unpin(t_ep);
    if(r_ep != 0)
      ep_unpin(r_ep);
  }
}

static struct proc *ep_notify_locked(struct ipc_endpoint *ep, uint64 bits, int defer_wakeup);
static struct proc *ep_wake_async_locked(struct ipc_endpoint *ep, int defer_wakeup);
static void ep_wake_dead_queues(struct ipc_endpoint *ep, struct ipc_async_slot **dead_async_out);

// Finalize delivery of an ASYNC_COMPLETING slot onto its reply_ep->compq
// (or discard & free it if caller cancelled or reply_ep epoch ended).
// Caller must hold NO locks (except push_off() when handoff_out != 0).
static int
async_finish_complete(struct ipc_async_slot *s, struct proc **handoff_out)
{
  struct ipc_endpoint *rep_ep = s->reply_ep;
  uint64 rep_epoch = s->reply_ep_epoch;
  struct proc *woken_recv = 0;
  int delivered = 0;
  struct ipc_async_slot *reap_slot = 0;

  acquire(&rep_ep->lock);
  acquire(&async_lock);

  int ep_live = (rep_ep->receiver != 0 && rep_ep->receiver_epoch == rep_epoch);
  if(ep_live){
    if(rep_ep->async_inflight_refs <= 0)
      panic("async_finish_complete: inflight underflow");
    rep_ep->async_inflight_refs--;
  }

  if(ep_live && !s->cancelled){
    s->state = ASYNC_COMPLETED;
    compq_push_locked(rep_ep, s);
    release(&async_lock);
    woken_recv = ep_wake_async_locked(rep_ep, handoff_out != 0);
    release(&rep_ep->lock);
    delivered = 1;
  } else {
    s->state = ASYNC_REAPING;
    s->comp_next = 0;
    reap_slot = s;
    release(&async_lock);
    if(ep_live)
      ep_wake_dead_queues(rep_ep, 0);
    release(&rep_ep->lock);
  }

  if(handoff_out){
    if(woken_recv != 0)
      *handoff_out = woken_recv;
    else
      pop_off();
  }
  if(reap_slot != 0)
    async_free_reap_list(reap_slot);

  return delivered ? EIPC_OK : EIPC_DEAD;
}

// Must run strictly outside ep->lock and async_lock.
static void
async_finish_dead_list(struct ipc_async_slot *head)
{
  while(head != 0){
    struct ipc_async_slot *next = head->comp_next;
    head->comp_next = 0;
    async_finish_complete(head, 0);
    head = next;
  }
}

// Detach all completed AsyncCall items sitting on ep->compq into *reap_out
// as ASYNC_REAPING so the caller frees them after releasing ep->lock.
// Caller must hold ep->lock.
static void
ep_take_compq_for_reap_locked(struct ipc_endpoint *ep, struct ipc_async_slot **reap_out)
{
  acquire(&async_lock);
  struct ipc_async_slot *s;
  while((s = compq_pop_locked(ep)) != 0){
    s->state = ASYNC_REAPING;
    s->comp_next = *reap_out;
    *reap_out = s;
  }
  ep->compq_cnt = 0;
  release(&async_lock);
}

// Cancel one specific pending caller identified by rcvid on server srv.
static void
cancel_reply_rcvid(struct proc *srv, uint64 rcvid, int err)
{
  int is_async = 0;
  int aidx = -1;
  struct proc *caller = 0;
  uint64 gen = 0;
  if(decode_rcvid(rcvid, &is_async, &caller, &aidx, &gen) != EIPC_OK)
    return;

  if(is_async){
    struct ipc_async_slot *slot = 0;
    acquire(&async_lock);
    struct ipc_async_slot *s = async_slot_by_idx_locked(aidx);
    if(s != 0 &&
       s->state == ASYNC_IN_SERVICE &&
       s->replier == srv &&
       s->caller_gen == gen){
      s->state = ASYNC_COMPLETING;
      s->replier = 0;
      s->caller_gen = 0;
      s->ipc_ret = err;
      memset(&s->reply_buf, 0, sizeof(s->reply_buf));
      slot = s;
    }
    release(&async_lock);
    if(slot != 0)
      async_finish_complete(slot, 0);
    return;
  }

  if(caller == srv)
    return;

  int woke = 0;
  lock_two_procs(srv, caller);
  if(caller->state == BLOCKED_REPLY &&
     caller->ipc_replier == srv &&
     caller->ipc_caller_gen == gen){
    caller->ipc_replier = 0;
    caller->ipc_caller_gen = 0;
    caller->ipc_ret = err;
    caller->state = RUNNABLE;
    woke = 1;
  }
  unlock_two_procs(srv, caller);
  if(woke)
    wakeup_one_idle_cpu();
}

// Cancel all unanswered sync & async callers attached to server srv with error err.
static void
cancel_all_pending_callers(struct proc *srv, int err)
{
  int woke = 0;
  for(int i = 0; i < NPROC; i++){
    struct proc *caller = &proc[i];
    if(caller == srv)
      continue;
    if(READ_ONCE(caller->state) != BLOCKED_REPLY)
      continue;
    lock_two_procs(srv, caller);
    if(caller->state == BLOCKED_REPLY && caller->ipc_replier == srv){
      caller->ipc_replier = 0;
      caller->ipc_caller_gen = 0;
      caller->ipc_ret = err;
      caller->state = RUNNABLE;
      woke++;
    }
    unlock_two_procs(srv, caller);
  }
  if(woke > 0)
    wakeup_n_idle_cpus(woke);

  struct ipc_async_slot *dead_async = 0;
  acquire(&async_lock);
  int cur = 0;
  struct ipc_async_slot *s;
  while((s = (struct ipc_async_slot *)kpool_next_used_locked(&async_kpool, &cur)) != 0){
    if(s->state == ASYNC_IN_SERVICE && s->replier == srv){
      s->state = ASYNC_COMPLETING;
      s->replier = 0;
      s->caller_gen = 0;
      s->ipc_ret = err;
      memset(&s->reply_buf, 0, sizeof(s->reply_buf));
      s->comp_next = dead_async;
      dead_async = s;
    }
  }
  release(&async_lock);

  if(dead_async != 0)
    async_finish_dead_list(dead_async);
}

// Wake queued senders or waiting receiver when an endpoint loses its receiver
// or all current and potential producers (CAP_W, CAP_N, CAP_GRANT_W, ksources_refs,
// async_inflight_refs, compq). Caller must hold ep->lock.
// Any queued AsyncCall slots popped on receiver death are returned via dead_async_out
// so the caller can complete them AFTER releasing ep->lock.
static void
ep_wake_dead_queues(struct ipc_endpoint *ep, struct ipc_async_slot **dead_async_out)
{
  int woke = 0;
  if(ep->receiver == 0){
    struct ipc_sq_node *node;
    while((node = sendq_pop(ep)) != 0){
      if(node->is_async){
        struct ipc_async_slot *slot = (struct ipc_async_slot *)node->obj;
        acquire(&async_lock);
        if(slot->state == ASYNC_QUEUED){
          slot->state = ASYNC_COMPLETING;
          slot->ipc_ret = EIPC_DEAD;
          memset(&slot->reply_buf, 0, sizeof(slot->reply_buf));
          if(dead_async_out){
            slot->comp_next = *dead_async_out;
            *dead_async_out = slot;
          }
        }
        release(&async_lock);
      } else {
        struct proc *s = (struct proc *)node->obj;
        acquire(&s->lock);
        s->ipc_wait_ep = 0;
        s->ipc_ret = EIPC_DEAD;
        s->state = RUNNABLE;
        release(&s->lock);
        woke++;
      }
    }
  }
  int no_sources = ep->recv_events_only
                     ? !ep_has_potential_events_locked(ep)
                     : !ep_has_potential_producers_locked(ep);
  if(no_sources && ep->compq_head == 0 && ep->notify_pending == 0){
    struct proc *r = take_recv_waiter_locked(ep);
    if(r != 0){
      acquire(&r->lock);
      r->ipc_wait_ep = 0;
      r->ipc_ret = EIPC_DEAD;
      r->state = RUNNABLE;
      release(&r->lock);
      woke++;
    }
  }
  if(woke > 0)
    wakeup_n_idle_cpus(woke);
}

// Deliver an asynchronous notification bitmask to ep (non-blocking, ISR-safe).
// Caller must hold ep->lock. Returns woken receiver proc if a waiter was woken.
static struct proc *
ep_notify_locked(struct ipc_endpoint *ep, uint64 bits, int defer_wakeup)
{
  if(bits == 0)
    return 0;

  struct proc *r = take_recv_waiter_locked(ep);
  if(r != 0){
    uint64 merged = ep->notify_pending | bits;
    ep->notify_pending = 0;
    memset(&r->ipc_buf, 0, sizeof(r->ipc_buf));
    r->ipc_buf.type = IPC_MSG_NOTIFY;
    r->ipc_buf.notify = merged;

    acquire(&r->lock);
    r->ipc_wait_ep = 0;
    r->ipc_ret = EIPC_OK;
    r->state = RUNNABLE;
    release(&r->lock);
    if(!defer_wakeup)
      wakeup_one_idle_cpu();
    return r;
  } else {
    ep->notify_pending |= bits;
    return 0;
  }
}

// Wake a BLOCKED_RECV waiter on ep when a completed AsyncCall item enters compq.
// Marks r->ipc_buf.type = 0 so do_ipc_recv_inner loops back to Priority 1 to
// dequeue ep->compq_head with live compq_cnt and fault-safe two-phase copyout.
// Caller must hold ep->lock. Returns woken receiver proc if a waiter was woken.
static struct proc *
ep_wake_async_locked(struct ipc_endpoint *ep, int defer_wakeup)
{
  struct proc *r = take_recv_waiter_locked(ep);
  if(r != 0){
    r->ipc_buf.type = 0;

    acquire(&r->lock);
    r->ipc_wait_ep = 0;
    r->ipc_ret = EIPC_OK;
    r->state = RUNNABLE;
    release(&r->lock);
    if(!defer_wakeup)
      wakeup_one_idle_cpu();
    return r;
  }
  return 0;
}

//
// Kernel-internal Endpoint API (used by subsystems such as irq.c)
//

// When ep_gen_out != 0, also requires a live receiver and snapshots epoch.
int
ipc_cap_resolve(struct proc *p, int cap, uint32 req_rights,
                struct ipc_endpoint **ep_out, uint64 *ep_gen_out,
                uint64 *badge_out)
{
  struct ipc_endpoint *ep = 0;
  uint64 badge = 0;
  int rc = lookup_cap(p, cap, req_rights, &ep, &badge);
  if(rc < 0)
    return rc;

  if(ep_gen_out){
    acquire(&ep->lock);
    if(ep->receiver == 0 || ep->receiver_epoch == 0){
      release(&ep->lock);
      return EIPC_DEAD;
    }
    *ep_gen_out = ep->receiver_epoch;
    release(&ep->lock);
  }
  if(ep_out)
    *ep_out = ep;
  if(badge_out)
    *badge_out = badge;
  return EIPC_OK;
}

int
ipc_ep_epoch_alive(struct ipc_endpoint *ep, uint64 ep_gen)
{
  if(ep == 0 || ep_gen == 0)
    return 0;
  acquire(&ep->lock);
  int alive = (ep->receiver != 0 && ep->receiver_epoch == ep_gen);
  release(&ep->lock);
  return alive;
}

// Keeps blocking ipc_recv() alive even with zero user CAP_W/CAP_N caps.
int
ipc_ep_attach_ksource(struct ipc_endpoint *ep, uint64 ep_gen)
{
  if(ep == 0)
    return EIPC_INVAL;
  acquire(&ep->lock);
  if(ep_gen == 0 || ep->receiver == 0 || ep->receiver_epoch != ep_gen){
    release(&ep->lock);
    return EIPC_DEAD;
  }
  ep->ksources_refs++;
  release(&ep->lock);
  return EIPC_OK;
}

void
ipc_ep_detach_ksource(struct ipc_endpoint *ep, uint64 ep_gen)
{
  if(ep == 0 || ep_gen == 0)
    return;
  acquire(&ep->lock);
  if(ep->receiver != 0 && ep->receiver_epoch == ep_gen && ep->ksources_refs > 0){
    ep->ksources_refs--;
    ep_wake_dead_queues(ep, 0);
  }
  release(&ep->lock);
}

// ISR-safe; silently drops notifications whose ep_gen no longer matches.
void
ipc_ep_notify(struct ipc_endpoint *ep, uint64 ep_gen, uint64 bits)
{
  if(ep == 0 || ep_gen == 0)
    return;
  acquire(&ep->lock);
  if(ep->receiver != 0 && ep->receiver_epoch == ep_gen)
    (void)ep_notify_locked(ep, bits, 0);
  release(&ep->lock);
}

// Enforce strict process-bound DAG dependency topology order on blocking IPC:
// - Untiered processes (topo_tier == PROC_TIER_FREE) may freely communicate among
//   themselves and call down into tiered services.
// - Tiered processes (topo_tier > PROC_TIER_FREE) may ONLY block on strictly
//   higher-numbered downstream receiver processes (caller_tier < recv_tier),
//   truncating lateral same-tier, upward service, and upward user callbacks.
// Caller must hold ep->lock and have verified ep->receiver != 0.
static int
ipc_check_topo_locked(struct proc *self, struct ipc_endpoint *ep)
{
  int caller_tier = __atomic_load_n(&self->topo_tier, __ATOMIC_RELAXED);
  if(caller_tier == PROC_TIER_FREE)
    return EIPC_OK;
  int recv_tier = __atomic_load_n(&ep->receiver->topo_tier, __ATOMIC_ACQUIRE);
  if(caller_tier >= recv_tier)
    return EIPC_TOPO;
  return EIPC_OK;
}
// Decode a synchronous caller rcvid (rejecting async rcvid slots and self).
int
ipc_resolve_sync_caller(struct proc *srv, uint64 rcvid,
                        struct proc **caller_out, uint64 *gen_out)
{
  int is_async = 0;
  struct proc *caller = 0;
  uint64 gen = 0;
  int rc = decode_rcvid(rcvid, &is_async, &caller, 0, &gen);
  if(rc != EIPC_OK)
    return rc;
  if(is_async || caller == 0 || caller == srv)
    return EIPC_PERM;
  if(caller_out)
    *caller_out = caller;
  if(gen_out)
    *gen_out = gen;
  return EIPC_OK;
}

static void cancel_caller_async_slots(struct proc *p, struct ipc_endpoint *filter_ep, uint64 filter_epoch);

// Close one capability slot of process p.
// CAP_R close detaches epoch, drains compq/async calls, unbinds kernel sources
// outside locks, and unpins ep last so empty chunk pages free safely.
static int
ipc_close_slot(struct proc *p, int cap)
{
  if(cap < 0 || cap >= NOIPC || !p->ipc_caps[cap].used)
    return EIPC_INVAL;

  struct ipc_endpoint *ep = p->ipc_caps[cap].ep;
  uint32 rights = p->ipc_caps[cap].rights;

  // Pin ep across cap drop and all post-unlock teardown (dead_async,
  // cancel_caller_async_slots, irq_unbind_ep, pm_unbind_ep) so ep and its
  // dynamic chunk page cannot be reclaimed while cleanup is in flight.
  ep_pin(ep);

  p->ipc_caps[cap].used = 0;
  p->ipc_caps[cap].rights = 0;
  p->ipc_caps[cap].badge = 0;
  p->ipc_caps[cap].ep = 0;
  memset(p->ipc_caps[cap].name, 0, sizeof(p->ipc_caps[cap].name));

  int detach_ksources = 0;
  int dropped_last_cap = 0;
  uint64 dead_epoch = 0;
  struct ipc_async_slot *dead_compq = 0;
  struct ipc_async_slot *dead_async = 0;
  acquire(&ep->lock);
  if(rights & CAP_R){
    if(ep->receiver != p)
      panic("ipc_close_slot: CAP_R owner mismatch");
    if(ep->recv_waiter == p){
      ep->recv_waiter = 0;
      ep->recv_events_only = 0;
    }
    dead_epoch = ep->receiver_epoch;
    ep->receiver = 0;
    ep->receiver_epoch = 0;
    ep->notify_pending = 0;
    ep->async_inflight_refs = 0;
    ep_take_compq_for_reap_locked(ep, &dead_compq);
    if(ep->ksources_refs > 0){
      detach_ksources = 1;
      ep->ksources_refs = 0;
    }
  }
  ep_drop_caps_locked(ep, rights);
  ep_wake_dead_queues(ep, &dead_async);
  if(ep->refcnt == 0){
    ep->notify_pending = 0;
    dropped_last_cap = 1;
  }
  release(&ep->lock);

  if(dead_compq != 0)
    async_free_reap_list(dead_compq);
  if(dead_async != 0)
    async_finish_dead_list(dead_async);
  if((rights & CAP_R) && dead_epoch != 0)
    cancel_caller_async_slots(p, ep, dead_epoch);
  if(detach_ksources){
    irq_unbind_ep(ep, dead_epoch);
    pm_unbind_ep(ep, dead_epoch);
    timer_unbind_ep(ep, dead_epoch);
  }

  ep_unpin_ex(ep, dropped_last_cap);
  return EIPC_OK;
}

// Lifecycle hooks called from proc.c
void
ipc_proc_init(struct proc *p)
{
  __atomic_store_n(&p->topo_tier, PROC_TIER_FREE, __ATOMIC_RELEASE);
  memset(p->ipc_caps, 0, sizeof(p->ipc_caps));
  memset(&p->ipc_buf, 0, sizeof(p->ipc_buf));
  memset(&p->ipc_reply_buf, 0, sizeof(p->ipc_reply_buf));
  p->ipc_ret = 0;
  p->ipc_need_reply = 0;
  p->ipc_wait_ep = 0;
  p->ipc_replier = 0;
  p->ipc_caller_gen = 0;
  memset(p->ipc_grants, 0, sizeof(p->ipc_grants));
  p->ipc_ngrants = 0;
  p->ipc_grant_in_use = 0;
  proc_sq_nodes[p->slot].next = 0;
  proc_sq_nodes[p->slot].is_async = 0;
  proc_sq_nodes[p->slot].obj = p;
  acquire(&async_lock);
  proc_async_cnt[p->slot] = 0;
  async_drain_waiter[p->slot] = 0;
  release(&async_lock);
}

// Inherit CAP_W/CAP_N only when copy_caps != 0 (never CAP_R/CAP_GRANT_*).
void
ipc_proc_fork(struct proc *parent, struct proc *child, int copy_caps)
{
  int ptier = __atomic_load_n(&parent->topo_tier, __ATOMIC_ACQUIRE);
  __atomic_store_n(&child->topo_tier, ptier, __ATOMIC_RELEASE);

  if(!copy_caps)
    return;

  for(int i = 0; i < NOIPC; i++){
    if(!parent->ipc_caps[i].used)
      continue;
    uint32 rights = parent->ipc_caps[i].rights;
    // Only pure data-plane producer capabilities (CAP_W / CAP_N) inherit across
    // fork(). CAP_R (unique receiver identity) and CAP_GRANT_* (control-plane
    // authorities) are non-inheritable and must be delegated via ipc_cap_grant().
    if((rights & (CAP_R | CAP_GRANT_R | CAP_GRANT_W)) != 0)
      continue;

    struct ipc_endpoint *ep = parent->ipc_caps[i].ep;
    acquire(&ep->lock);
    ep_hold_caps_locked(ep, rights);
    release(&ep->lock);
    child->ipc_caps[i] = parent->ipc_caps[i];
  }
}

// Advance receiver_epoch across execve(), reaping old-epoch completions and
// detaching old kernel sources while preserving new-epoch notifications.
static void
ep_reset_receiver_image(struct proc *p, struct ipc_endpoint *ep)
{
  int detach_ksources = 0;
  uint64 old_epoch = 0;
  struct ipc_async_slot *dead_compq = 0;

  acquire(&ep->lock);
  if(ep->receiver != p)
    panic("ep_reset_receiver_image: CAP_R owner mismatch");
  if(ep->recv_waiter == p)
    ep->recv_waiter = 0;
  old_epoch = ep->receiver_epoch;
  ep->receiver_epoch = alloc_receiver_epoch();
  ep->async_inflight_refs = 0;
  ep_take_compq_for_reap_locked(ep, &dead_compq);
  if(ep->ksources_refs > 0){
    detach_ksources = 1;
    ep->ksources_refs = 0;
    ep->notify_pending = 0;
  }
  release(&ep->lock);

  if(dead_compq != 0)
    async_free_reap_list(dead_compq);

  if(!detach_ksources)
    return;

  // Old-epoch kernel notifications are rejected by ep_gen in ipc_ep_notify(),
  // so do not clear notify_pending a second time and drop valid new-epoch CAP_N bits.
  irq_unbind_ep(ep, old_epoch);
  pm_unbind_ep(ep, old_epoch);
  timer_unbind_ep(ep, old_epoch);
}

static inline void
ep_drop_async_ref_locked(struct ipc_endpoint *ep, uint64 epoch)
{
  if(ep->receiver != 0 && ep->receiver_epoch == epoch &&
     ep->async_inflight_refs > 0)
    ep->async_inflight_refs--;
}

static inline int
async_slot_matches(const struct ipc_async_slot *s, struct proc *p,
                   struct ipc_endpoint *filter_ep, uint64 filter_epoch)
{
  if(s->state == ASYNC_FREE || s->caller != p)
    return 0;
  return filter_ep == 0 ||
         (s->reply_ep == filter_ep && s->reply_ep_epoch == filter_epoch);
}

// Cancel and drain AsyncCall slots initiated by p (either all slots when
// filter_ep == 0, or slots bound to (filter_ep, filter_epoch) on reply_cap close).
// Preserves strict ep->lock -> async_lock -> p->lock order.
static void
cancel_caller_async_slots(struct proc *p, struct ipc_endpoint *filter_ep,
                          uint64 filter_epoch)
{
  for(;;){
    struct ipc_endpoint *queued_ep = 0;
    struct ipc_endpoint *reply_ep = 0;
    int need_wait = 0;

    // Phase 1 (async_lock): mark cancelled and pick at most one ep to lock next
    // (never invert ep->lock -> async_lock), or wait for active grant/reap drain.
    acquire(&async_lock);
    if(proc_async_cnt[p->slot] == 0){
      release(&async_lock);
      return;
    }

    int cur = 0;
    struct ipc_async_slot *s;
    while((s = (struct ipc_async_slot *)kpool_next_used_locked(&async_kpool, &cur)) != 0){
      if(!async_slot_matches(s, p, filter_ep, filter_epoch))
        continue;
      s->cancelled = 1;
      if(s->state == ASYNC_QUEUED){
        if(queued_ep == 0){
          queued_ep = s->target_ep;
          ep_pin(queued_ep);
        }
      } else if(s->state == ASYNC_DETACHING || s->state == ASYNC_COMPLETED){
        if(reply_ep == 0){
          reply_ep = s->reply_ep;
          ep_pin(reply_ep);
        }
      } else if(s->state == ASYNC_IN_SERVICE){
        if(s->grant_in_use > 0){
          need_wait = 1;
        } else {
          s->replier = 0;
          s->caller_gen = 0;
          s->state = ASYNC_DETACHING;
          if(reply_ep == 0){
            reply_ep = s->reply_ep;
            ep_pin(reply_ep);
          }
        }
      } else if(s->state == ASYNC_COMPLETING || s->state == ASYNC_REAPING){
        need_wait = 1;
      }
    }

    if(queued_ep == 0 && reply_ep == 0){
      if(!need_wait){
        if(filter_ep == 0 && proc_async_cnt[p->slot] != 0)
          panic("cancel_caller_async_slots: quota leak");
        async_drain_waiter[p->slot] = 0;
        release(&async_lock);
        return;
      }
      struct proc *waiter = myproc();
      async_drain_waiter[p->slot] = waiter;
      acquire(&waiter->lock);
      release(&async_lock);
      waiter->chan = &p->ipc_grant_in_use;
      waiter->state = SLEEPING;
      sched();
      waiter->chan = 0;
      release(&waiter->lock);
      acquire(&async_lock);
      if(async_drain_waiter[p->slot] == waiter)
        async_drain_waiter[p->slot] = 0;
      release(&async_lock);
      continue;
    }
    release(&async_lock);

    if(queued_ep != 0){
      acquire(&queued_ep->lock);
      acquire(&async_lock);
      cur = 0;
      while((s = (struct ipc_async_slot *)kpool_next_used_locked(&async_kpool, &cur)) != 0){
        if(s->state == ASYNC_QUEUED && s->target_ep == queued_ep &&
           async_slot_matches(s, p, filter_ep, filter_epoch)){
          sendq_remove_node(queued_ep, &s->sq_node);
          s->cancelled = 1;
          s->state = ASYNC_DETACHING;
          if(reply_ep == 0){
            reply_ep = s->reply_ep;
            ep_pin(reply_ep);
          }
        }
      }
      release(&async_lock);
      release(&queued_ep->lock);
      ep_unpin(queued_ep);
    }

    if(reply_ep != 0){
      struct ipc_async_slot *reap_list = 0;
      acquire(&reply_ep->lock);
      acquire(&async_lock);
      cur = 0;
      while((s = (struct ipc_async_slot *)kpool_next_used_locked(&async_kpool, &cur)) != 0){
        if(s->reply_ep != reply_ep ||
           !async_slot_matches(s, p, filter_ep, filter_epoch))
          continue;
        if(s->state == ASYNC_DETACHING){
          ep_drop_async_ref_locked(reply_ep, s->reply_ep_epoch);
          s->state = ASYNC_REAPING;
          s->comp_next = reap_list;
          reap_list = s;
        } else if(s->state == ASYNC_COMPLETED){
          compq_remove_locked(reply_ep, s);
          s->state = ASYNC_REAPING;
          s->comp_next = reap_list;
          reap_list = s;
        }
      }
      release(&async_lock);
      ep_wake_dead_queues(reply_ep, 0);
      release(&reply_ep->lock);
      if(reap_list != 0)
        async_free_reap_list(reap_list);
      ep_unpin(reply_ep);
    }
  }
}

// Clear IPC state bound to p's current user image (caller-owned AsyncCall slots,
// in-flight BLOCKED_REPLY / async callers, targeted kernel sessions, and active
// IRQ routes), advancing receiver_epoch on retained CAP_R slots while leaving
// p->ipc_caps[] intact.
void
ipc_proc_clear_image(struct proc *p)
{
  if(p->ipc_grant_in_use != 0)
    panic("ipc_proc_clear_image: grant in use");

  cancel_caller_async_slots(p, 0, 0);
  cancel_all_pending_callers(p, EIPC_DEAD);

  for(int i = 0; i < NOIPC; i++){
    if(p->ipc_caps[i].used && (p->ipc_caps[i].rights & CAP_R))
      ep_reset_receiver_image(p, p->ipc_caps[i].ep);
  }
}

// Close all capabilities held by p on process destruction or fork rollback.
void
ipc_proc_close_caps(struct proc *p)
{
  for(int i = 0; i < NOIPC; i++){
    if(p->ipc_caps[i].used)
      ipc_close_slot(p, i);
  }
}

// Safely wake a killed process that is blocked in IPC.
// Called by kkill() after setting p->killed = 1 and releasing p->lock.
void
ipc_proc_kill(struct proc *p, int pid)
{
  acquire(&p->lock);

  // Loop in case p transitions from BLOCKED_SEND -> BLOCKED_REPLY during lock drop.
  while(p->pid == pid &&
        (p->state == BLOCKED_SEND || p->state == BLOCKED_RECV || p->state == BLOCKED_REPLY)){
    if(p->state == BLOCKED_SEND || p->state == BLOCKED_RECV){
      struct ipc_endpoint *ep = p->ipc_wait_ep;
      if(ep == 0){
        release(&p->lock);
        return;
      }
      ep_pin(ep);
      release(&p->lock);

      acquire(&ep->lock);
      acquire(&p->lock);
      if(p->pid == pid && p->ipc_wait_ep == ep &&
         (p->state == BLOCKED_SEND || p->state == BLOCKED_RECV)){
        if(p->state == BLOCKED_SEND)
          sendq_remove(ep, p);
        else if(ep->recv_waiter == p){
          ep->recv_waiter = 0;
          ep->recv_events_only = 0;
        }
        p->ipc_wait_ep = 0;
        p->ipc_ret = EIPC_INTR;
        p->state = RUNNABLE;
        release(&p->lock);
        release(&ep->lock);
        ep_unpin(ep);
        wakeup_one_idle_cpu();
        return;
      }
      // State changed in the window; drop ep->lock, unpin ep outside locks,
      // and re-evaluate under p->lock.
      release(&p->lock);
      release(&ep->lock);
      ep_unpin(ep);
      acquire(&p->lock);
    } else if(p->state == BLOCKED_REPLY){
      struct proc *srv = p->ipc_replier;
      release(&p->lock);
      if(srv == 0)
        return;

      lock_two_procs(p, srv);
      if(p->pid == pid && p->state == BLOCKED_REPLY && p->ipc_replier == srv){
        p->ipc_replier = 0;
        p->ipc_caller_gen = 0;
        p->ipc_ret = EIPC_INTR;
        p->state = RUNNABLE;
        unlock_two_procs(p, srv);
        wakeup_one_idle_cpu();
        return;
      }
      unlock_two_procs(p, srv);
      acquire(&p->lock);
    }
  }

  release(&p->lock);
}

// Drain any active cross-space copies and clear call-scoped memory grants.
// Caller must hold self->lock (with noff == 1).
static void
drain_and_clear_grants_locked(struct proc *self)
{
  while(self->ipc_grant_in_use > 0){
    self->chan = &self->ipc_grant_in_use;
    self->state = SLEEPING;
    sched();
    self->chan = 0;
  }
  self->ipc_ngrants = 0;
  memset(self->ipc_grants, 0, sizeof(self->ipc_grants));
}

// Copies in outgoing request + grants (all 64-bit tag values allowed) and stamps
// authenticated badge, sender_pid, and grant metadata.
static int
ipc_copyin_req_and_grants(struct proc *self, uint64 badge,
                          uint64 ureq, uint64 ugrants, int ngrants,
                          struct ipc_request_msg *kreq,
                          struct ipc_grant *kgrants)
{
  if(ureq == 0 || ngrants < 0 || ngrants > NIPC_GRANTS)
    return EIPC_INVAL;
  if(ngrants > 0 && ugrants == 0)
    return EIPC_INVAL;

  memset(kgrants, 0, sizeof(struct ipc_grant) * NIPC_GRANTS);
  if(ngrants > 0){
    if(copyin(self, self->pagetable, (char *)kgrants, ugrants,
              (uint64)ngrants * sizeof(struct ipc_grant)) < 0)
      return EIPC_INVAL;
    for(int i = 0; i < ngrants; i++){
      if((kgrants[i].flags & ~IPC_GRANT_ALL) != 0)
        return EIPC_INVAL;
      if(kgrants[i].flags == IPC_GRANT_NONE){
        if(kgrants[i].len != 0)
          return EIPC_INVAL;
        kgrants[i].va = 0;
      } else if(kgrants[i].len > 0){
        if(kgrants[i].va >= MAXVA ||
           (uint64)kgrants[i].len > MAXVA - kgrants[i].va)
          return EIPC_INVAL;
      }
    }
  }

  if(copyin(self, self->pagetable, (char *)kreq, ureq, sizeof(*kreq)) < 0)
    return EIPC_INVAL;

  kreq->badge = badge;
  kreq->rcvid = 0;
  kreq->sender_pid = self->pid;
  for(int i = 0; i < NIPC_GRANTS; i++){
    kreq->grant_len[i] = (i < ngrants) ? kgrants[i].len : 0;
    kreq->grant_flags[i] = (i < ngrants) ? kgrants[i].flags : 0;
  }
  return EIPC_OK;
}

// Core send / call / call_grant implementation.
// Enforces DAG order and drains active grant_copy refs before return.
static int
do_ipc_send(struct proc *self, struct ipc_endpoint *ep, uint64 badge,
            uint64 ureq_addr, int is_call, uint64 uresp_addr,
            uint64 ugrants_addr, int ngrants)
{
  if(!is_call && ngrants > 0)
    return EIPC_INVAL;

  memset(&self->ipc_buf, 0, sizeof(self->ipc_buf));
  int rc = ipc_copyin_req_and_grants(self, badge, ureq_addr, ugrants_addr,
                                     ngrants, &self->ipc_buf.req, self->ipc_grants);
  if(rc != EIPC_OK)
    return rc;
  self->ipc_buf.type = IPC_MSG_REQUEST;

  acquire(&ep->lock);
  // Fail fast whenever no active CAP_R receiver exists, even if CAP_GRANT_R
  // remains held by a supervisor, preserving crash isolation for stateful services.
  if(ep->receiver == 0){
    release(&ep->lock);
    return EIPC_DEAD;
  }
  if(ipc_check_topo_locked(self, ep) != EIPC_OK){
    release(&ep->lock);
    return EIPC_TOPO;
  }
  // Reject self-call: the sole receiver cannot block in send/call on itself.
  if(ep->receiver == self){
    release(&ep->lock);
    return EIPC_BUSY;
  }

  // Fast path for one-way ipc_send (does not consume a server reply slot).
  // Do not pop an IPC_RECV_EVENTS_ONLY waiter: enqueue onto ep->sendq instead.
  if(!is_call){
    if(ep->recv_waiter != 0 && !ep->recv_events_only){
      struct proc *srv = take_recv_waiter_locked(ep);
      srv->ipc_buf = self->ipc_buf;
      acquire(&srv->lock);
      srv->ipc_wait_ep = 0;
      srv->ipc_ret = EIPC_OK;
      srv->state = RUNNABLE;
      release(&srv->lock);
      release(&ep->lock);
      wakeup_one_idle_cpu();
      return EIPC_OK;
    }
  } else if(ep->recv_waiter != 0 && !ep->recv_events_only){
    // Fast path for ipc_call / ipc_call_grant: hand off directly to waiting receiver.
    struct proc *srv = ep->recv_waiter;
    lock_two_procs(self, srv);
    if(self->killed){
      unlock_two_procs(self, srv);
      release(&ep->lock);
      return EIPC_INTR;
    }
    ep->recv_waiter = 0;
    ep->recv_events_only = 0;

    uint64 rcvid = bind_reply_caller_locked(srv, self);
    self->ipc_ngrants = ngrants;

    srv->ipc_buf = self->ipc_buf;
    srv->ipc_buf.type = IPC_MSG_REQUEST;
    srv->ipc_buf.req.rcvid = rcvid;
    srv->ipc_wait_ep = 0;
    srv->ipc_ret = EIPC_OK;
    srv->state = RUNNABLE;

    self->ipc_wait_ep = 0;
    self->ipc_ret = EIPC_OK;
    self->state = BLOCKED_REPLY;

    release(&srv->lock);
    release(&ep->lock);
    sched_set_next(srv);
    // Only self->lock is held here (noff == 1), satisfying sched().
    sched();
    drain_and_clear_grants_locked(self);
    int ret = self->ipc_ret;
    release(&self->lock);

    if(ret == EIPC_OK && uresp_addr != 0){
      if(copyout(self, self->pagetable, uresp_addr,
                 (char *)&self->ipc_reply_buf,
                 sizeof(self->ipc_reply_buf)) < 0)
        return EIPC_INVAL;
    }
    return ret;
  }

  // Slow path: no eligible receiver ready yet; enqueue self on ep->sendq.
  acquire(&self->lock);
  if(self->killed){
    release(&self->lock);
    release(&ep->lock);
    return EIPC_INTR;
  }

  if(is_call)
    self->ipc_ngrants = ngrants;
  self->ipc_need_reply = is_call;
  self->ipc_wait_ep = ep;
  self->ipc_ret = EIPC_OK;
  self->state = BLOCKED_SEND;
  sendq_push(ep, self);

  release(&ep->lock);
  // Hold only self->lock across sched().
  sched();
  if(is_call)
    drain_and_clear_grants_locked(self);
  int ret = self->ipc_ret;
  release(&self->lock);

  if(is_call && ret == EIPC_OK && uresp_addr != 0){
    if(copyout(self, self->pagetable, uresp_addr,
               (char *)&self->ipc_reply_buf,
               sizeof(self->ipc_reply_buf)) < 0)
      return EIPC_INVAL;
  }
  return ret;
}

// Core receive implementation.
// When handoff_peer != 0, caller enters with push_off() held (noff == 1) from
// do_ipc_reply_inner(); if self immediately blocks in BLOCKED_RECV, handoff_peer
// is handed directly to the local hart via sched_set_next() without sending an
// IPI, and otherwise wakeup_one_idle_cpu() wakes an idle hart for handoff_peer.
static int
do_ipc_recv_inner(struct proc *self, struct ipc_endpoint *ep,
                  uint64 umsg_addr, uint32 flags, struct proc *handoff_peer)
{
  if(umsg_addr == 0 || (flags & ~IPC_RECV_EVENTS_ONLY) != 0){
    if(handoff_peer != 0){
      pop_off();
      wakeup_one_idle_cpu();
    }
    return EIPC_INVAL;
  }
  int events_only = (flags & IPC_RECV_EVENTS_ONLY) != 0;
  int need_pop_handoff = (handoff_peer != 0);

retry:
  acquire(&ep->lock);
  if(need_pop_handoff){
    pop_off();
    need_pop_handoff = 0;
  }

  if(ep->receiver != self){
    release(&ep->lock);
    if(handoff_peer != 0){
      wakeup_one_idle_cpu();
      handoff_peer = 0;
    }
    return EIPC_DEAD;
  }

  // Priority 1: Dequeue the head completed AsyncCall item directly in msg.async
  // using two-phase peek -> copyout -> pop & reap (zero lost completions on fault).
  if(ep->compq_head != 0){
    struct ipc_async_slot *s = ep->compq_head;
    struct ipc_msg kmsg;
    memset(&kmsg, 0, sizeof(kmsg));
    kmsg.type = IPC_MSG_ASYNC;
    kmsg.async.cookie = s->cookie;
    kmsg.async.ipc_ret = s->ipc_ret;
    kmsg.async.more = (ep->compq_cnt > 1) ? (ep->compq_cnt - 1) : 0;
    kmsg.async.reply = s->reply_buf;
    release(&ep->lock);
    if(handoff_peer != 0){
      wakeup_one_idle_cpu();
      handoff_peer = 0;
    }

    if(copyout(self, self->pagetable, umsg_addr,
               (char *)&kmsg, sizeof(kmsg)) < 0)
      return EIPC_INVAL;

    struct ipc_async_slot *reap_slot = 0;
    acquire(&ep->lock);
    if(ep->receiver == self && ep->compq_head == s){
      acquire(&async_lock);
      (void)compq_pop_locked(ep);
      s->state = ASYNC_REAPING;
      s->comp_next = 0;
      reap_slot = s;
      release(&async_lock);
      ep_wake_dead_queues(ep, 0);
    }
    release(&ep->lock);
    if(reap_slot != 0)
      async_free_reap_list(reap_slot);
    return EIPC_OK;
  }

  // Priority 2: Consume pending asynchronous 64-bit notifications without blocking.
  if(ep->notify_pending != 0){
    memset(&self->ipc_buf, 0, sizeof(self->ipc_buf));
    self->ipc_buf.type = IPC_MSG_NOTIFY;
    self->ipc_buf.notify = ep->notify_pending;
    ep->notify_pending = 0;
    release(&ep->lock);
    if(handoff_peer != 0){
      wakeup_one_idle_cpu();
      handoff_peer = 0;
    }

    if(copyout(self, self->pagetable, umsg_addr,
               (char *)&self->ipc_buf, sizeof(self->ipc_buf)) < 0)
      return EIPC_INVAL;
    return EIPC_OK;
  }

  // Priority 3: Dequeue the next live FIFO sender (sync proc or AsyncCall slot)
  // from ep->sendq, unless IPC_RECV_EVENTS_ONLY is filtering for events only.
  struct ipc_sq_node *node;
  while(!events_only && (node = sendq_pop(ep)) != 0){
    if(node->is_async){
      struct ipc_async_slot *slot = (struct ipc_async_slot *)node->obj;
      acquire(&async_lock);
      if(slot->state != ASYNC_QUEUED || slot->cancelled){
        release(&async_lock);
        continue;
      }
      acquire(&self->lock);
      uint64 rcvid = bind_reply_async_locked(self, slot);
      memset(&self->ipc_buf, 0, sizeof(self->ipc_buf));
      self->ipc_buf.type = IPC_MSG_REQUEST;
      self->ipc_buf.req = slot->req_buf;
      self->ipc_buf.req.rcvid = rcvid;
      release(&self->lock);
      release(&async_lock);
      release(&ep->lock);
      if(handoff_peer != 0){
        wakeup_one_idle_cpu();
        handoff_peer = 0;
      }

      if(copyout(self, self->pagetable, umsg_addr,
                 (char *)&self->ipc_buf, sizeof(self->ipc_buf)) < 0){
        cancel_reply_rcvid(self, rcvid, EIPC_DEAD);
        return EIPC_INVAL;
      }
      return EIPC_OK;
    }

    struct proc *cli = (struct proc *)node->obj;

    if(!cli->ipc_need_reply){
      self->ipc_buf = cli->ipc_buf;
      self->ipc_buf.type = IPC_MSG_REQUEST;
      self->ipc_buf.req.rcvid = 0;

      acquire(&cli->lock);
      cli->ipc_wait_ep = 0;
      cli->ipc_ret = EIPC_OK;
      cli->state = RUNNABLE;
      release(&cli->lock);
      release(&ep->lock);
      int wake_cnt = (handoff_peer != 0) ? 2 : 1;
      handoff_peer = 0;
      wakeup_n_idle_cpus(wake_cnt);

      if(copyout(self, self->pagetable, umsg_addr,
                 (char *)&self->ipc_buf, sizeof(self->ipc_buf)) < 0)
        return EIPC_INVAL;
      return EIPC_OK;
    }

    // Sender used ipc_call(): bind pending reply and transition BLOCKED_SEND -> BLOCKED_REPLY.
    lock_two_procs(self, cli);
    uint64 rcvid = bind_reply_caller_locked(self, cli);
    self->ipc_buf = cli->ipc_buf;
    self->ipc_buf.type = IPC_MSG_REQUEST;
    self->ipc_buf.req.rcvid = rcvid;
    cli->ipc_wait_ep = 0;
    cli->state = BLOCKED_REPLY;
    unlock_two_procs(self, cli);
    release(&ep->lock);
    if(handoff_peer != 0){
      wakeup_one_idle_cpu();
      handoff_peer = 0;
    }

    if(copyout(self, self->pagetable, umsg_addr,
               (char *)&self->ipc_buf, sizeof(self->ipc_buf)) < 0){
      cancel_reply_rcvid(self, rcvid, EIPC_DEAD);
      return EIPC_INVAL;
    }
    return EIPC_OK;
  }

  // Priority 4: If no active producers (or no event sources under
  // IPC_RECV_EVENTS_ONLY) exist at all, return EOF/DEAD immediately.
  int has_sources = events_only
                      ? ep_has_potential_events_locked(ep)
                      : ep_has_potential_producers_locked(ep);
  if(!has_sources){
    release(&ep->lock);
    if(handoff_peer != 0){
      wakeup_one_idle_cpu();
      handoff_peer = 0;
    }
    return EIPC_DEAD;
  }

  // Slow path: park the sole receiver on ep->recv_waiter.
  acquire(&self->lock);
  if(self->killed){
    release(&self->lock);
    release(&ep->lock);
    if(handoff_peer != 0){
      wakeup_one_idle_cpu();
      handoff_peer = 0;
    }
    return EIPC_INTR;
  }

  self->ipc_wait_ep = ep;
  self->ipc_ret = EIPC_OK;
  self->state = BLOCKED_RECV;
  ep->recv_waiter = self;
  ep->recv_events_only = events_only;

  release(&ep->lock);
  if(handoff_peer != 0){
    sched_set_next(handoff_peer);
    handoff_peer = 0;
  }
  sched();
  int ret = self->ipc_ret;
  release(&self->lock);

  if(ret == EIPC_OK){
    if(self->ipc_buf.type == 0)
      goto retry;
    uint64 rcvid = (self->ipc_buf.type == IPC_MSG_REQUEST)
                     ? self->ipc_buf.req.rcvid : 0;
    if(copyout(self, self->pagetable, umsg_addr,
               (char *)&self->ipc_buf, sizeof(self->ipc_buf)) < 0){
      if(rcvid != 0)
        cancel_reply_rcvid(self, rcvid, EIPC_DEAD);
      return EIPC_INVAL;
    }
  }
  return ret;
}

static int
do_ipc_recv(struct proc *self, struct ipc_endpoint *ep,
            uint64 umsg_addr, uint32 flags)
{
  return do_ipc_recv_inner(self, ep, umsg_addr, flags, 0);
}

// Core reply implementation.
// When handoff_out != 0 and a waiting caller is transitioned to RUNNABLE,
// returns with push_off() held (noff == 1) and *handoff_out = caller so the
// caller can be handed off directly on the local hart without an IPI window.
static int
do_ipc_reply_inner(struct proc *self, uint64 rcvid, uint64 ureply_addr,
                   struct proc **handoff_out)
{
  if(handoff_out)
    *handoff_out = 0;
  if(ureply_addr == 0)
    return EIPC_INVAL;

  int is_async = 0;
  int aidx = -1;
  struct proc *caller = 0;
  uint64 gen = 0;
  int rc = decode_rcvid(rcvid, &is_async, &caller, &aidx, &gen);
  if(rc != EIPC_OK)
    return rc;

  struct ipc_reply_msg kreply;
  if(copyin(self, self->pagetable, (char *)&kreply, ureply_addr, sizeof(kreply)) < 0)
    return EIPC_INVAL;

  if(is_async){
    struct ipc_async_slot *slot = 0;
    acquire(&async_lock);
    struct ipc_async_slot *s = async_slot_by_idx_locked(aidx);
    if(s != 0 &&
       s->state == ASYNC_IN_SERVICE &&
       !s->cancelled &&
       s->replier == self &&
       s->caller_gen == gen){
      s->state = ASYNC_COMPLETING;
      s->replier = 0;
      s->caller_gen = 0;
      s->ipc_ret = EIPC_OK;
      s->reply_buf = kreply;
      slot = s;
    }
    release(&async_lock);
    if(slot == 0)
      return EIPC_DEAD;

    if(handoff_out)
      push_off();
    return async_finish_complete(slot, handoff_out);
  }

  if(caller == self)
    return EIPC_DEAD;

  if(handoff_out)
    push_off();

  int delivered = 0;
  lock_two_procs(self, caller);
  if(caller->state == BLOCKED_REPLY &&
     caller->ipc_replier == self &&
     caller->ipc_caller_gen == gen){
    caller->ipc_reply_buf = kreply;
    caller->ipc_ret = EIPC_OK;
    caller->ipc_replier = 0;
    caller->ipc_caller_gen = 0;
    caller->state = RUNNABLE;
    delivered = 1;
  }
  unlock_two_procs(self, caller);

  if(handoff_out){
    if(delivered)
      *handoff_out = caller;
    else
      pop_off();
  } else if(delivered){
    wakeup_one_idle_cpu();
  }

  return delivered ? EIPC_OK : EIPC_DEAD;
}

static int
do_ipc_reply(struct proc *self, uint64 rcvid, uint64 ureply_addr)
{
  return do_ipc_reply_inner(self, rcvid, ureply_addr, 0);
}

//
// System call handlers
//

// Dynamic chunk growth runs outside locks; static OOM reserve for PID 1/services.
static struct ipc_endpoint *
ep_alloc(struct proc *self, uint32 init_rights)
{
  struct ipc_endpoint *ep = 0;
  int can_grow = 0;

  acquire(&ep_pool_lock);
  ep = (struct ipc_endpoint *)kpool_alloc_locked(&ep_kpool, 0, 0, &can_grow);
  if(ep != 0){
    ep->has_caps = 1;
    ep->mem_pins = 0;
  }
  release(&ep_pool_lock);

  if(ep == 0 && can_grow){
    void *page = kalloc();
    if(page != 0){
      acquire(&ep_pool_lock);
      ep = (struct ipc_endpoint *)kpool_alloc_locked(&ep_kpool, 0, 0, 0);
      if(ep == 0 && kpool_install_page_locked(&ep_kpool, page) == 0){
        page = 0;
        ep = (struct ipc_endpoint *)kpool_alloc_locked(&ep_kpool, 0, 0, 0);
      }
      if(ep != 0){
        ep->has_caps = 1;
        ep->mem_pins = 0;
      }
      release(&ep_pool_lock);
      if(page != 0)
        kfree(page);
    }
  }

  if(ep == 0 && proc_has_ipc_oom_reserve(self)){
    acquire(&ep_pool_lock);
    ep = (struct ipc_endpoint *)kpool_alloc_locked(&ep_kpool, 1, 0, 0);
    if(ep != 0){
      ep->has_caps = 1;
      ep->mem_pins = 0;
    }
    release(&ep_pool_lock);
  }

  if(ep == 0)
    return 0;

  acquire(&ep->lock);
  ep->receiver_epoch = 0;
  ep->receiver = 0;
  ep->recv_waiter = 0;
  ep->recv_events_only = 0;
  ep->refcnt = 0;
  memset(ep->cap_refs, 0, sizeof(ep->cap_refs));
  ep->ksources_refs = 0;
  ep->async_inflight_refs = 0;
  ep->compq_cnt = 0;
  ep->sendq_head = 0;
  ep->sendq_tail = 0;
  ep->compq_head = 0;
  ep->compq_tail = 0;
  ep->notify_pending = 0;
  ep_hold_caps_locked(ep, init_rights);
  release(&ep->lock);
  return ep;
}

uint64
sys_ipc_ep_create(void)
{
  struct proc *p = myproc();
  int slot = alloc_cap_slot(p);
  if(slot < 0)
    return EIPC_NOSPACE;

  const uint32 init_rights = CAP_GRANT_R | CAP_GRANT_W;
  struct ipc_endpoint *ep = ep_alloc(p, init_rights);
  if(ep == 0)
    return EIPC_NOSPACE;

  // Return a pure control-plane factory capability (zero active receiver or
  // data-plane CAP_W/CAP_N refs, cap_refs[CAP_BIT_GRANT_R/W] == 1); data-plane
  // CAP_R / CAP_W / CAP_N are derived explicitly.
  p->ipc_caps[slot].used = 1;
  p->ipc_caps[slot].rights = init_rights;
  p->ipc_caps[slot].badge = 0;
  p->ipc_caps[slot].ep = ep;
  memset(p->ipc_caps[slot].name, 0, sizeof(p->ipc_caps[slot].name));
  return slot;
}

// CAP_GRANT_R mints unbadged CAP_R/CAP_GRANT_R; CAP_GRANT_W mints
// CAP_W/CAP_N/CAP_GRANT_W; badged caps cannot alter their badge.
static int
check_cap_derive(uint32 src_rights, uint64 src_badge,
                 uint32 new_rights, uint64 new_badge)
{
  if(new_rights == 0 || (new_rights & ~CAP_ALL) != 0)
    return EIPC_INVAL;

  uint32 mintable = 0;
  if(src_rights & CAP_GRANT_R)
    mintable |= (CAP_R | CAP_GRANT_R);
  if(src_rights & CAP_GRANT_W)
    mintable |= (CAP_W | CAP_N | CAP_GRANT_W);
  if((new_rights & ~mintable) != 0)
    return EIPC_PERM;

  // Receive and R-grant authorities never carry a sender identity badge.
  if((new_rights & (CAP_R | CAP_GRANT_R)) != 0 && new_badge != 0)
    return EIPC_INVAL;

  // Badge monotonicity: only an unbadged (src_badge == 0) capability may
  // stamp a new badge; already-badged capabilities cannot alter their badge.
  if(src_badge != 0 && new_badge != src_badge)
    return EIPC_PERM;

  return EIPC_OK;
}

// Minting CAP_R enforces single-receiver exclusivity (EIPC_BUSY if claimed).
uint64
sys_ipc_cap_mint(void)
{
  int src_cap, rights_int;
  uint64 badge;
  argint(0, &src_cap);
  argint(1, &rights_int);
  argaddr(2, &badge);

  uint32 new_rights = (uint32)rights_int;
  struct proc *p = myproc();
  struct ipc_endpoint *ep = 0;
  uint64 src_badge = 0;
  int rc = lookup_cap(p, src_cap, 0, &ep, &src_badge);
  if(rc < 0)
    return rc;

  rc = check_cap_derive(p->ipc_caps[src_cap].rights, src_badge, new_rights, badge);
  if(rc < 0)
    return rc;

  int dst_slot = alloc_cap_slot(p);
  if(dst_slot < 0)
    return EIPC_NOSPACE;

  acquire(&ep->lock);
  if(new_rights & CAP_R){
    if(ep->receiver != 0){
      release(&ep->lock);
      return EIPC_BUSY;
    }
    ep->receiver = p;
    ep->receiver_epoch = alloc_receiver_epoch();
  }
  ep_hold_caps_locked(ep, new_rights);
  release(&ep->lock);

  p->ipc_caps[dst_slot].used = 1;
  p->ipc_caps[dst_slot].rights = new_rights;
  p->ipc_caps[dst_slot].badge = badge;
  p->ipc_caps[dst_slot].ep = ep;
  memset(p->ipc_caps[dst_slot].name, 0, sizeof(p->ipc_caps[dst_slot].name));
  return dst_slot;
}

uint64
sys_ipc_close(void)
{
  int cap;
  argint(0, &cap);
  return ipc_close_slot(myproc(), cap);
}

// Assign, rename, or clear (when name == 0 or "") a process-local label on
// an active capability slot. Non-empty names are unique within p->ipc_caps[].
uint64
sys_ipc_cap_set_name(void)
{
  int cap;
  uint64 uname;
  argint(0, &cap);
  argaddr(1, &uname);

  struct proc *p = myproc();
  if(cap < 0 || cap >= NOIPC || !p->ipc_caps[cap].used)
    return EIPC_INVAL;

  if(uname == 0){
    memset(p->ipc_caps[cap].name, 0, sizeof(p->ipc_caps[cap].name));
    return EIPC_OK;
  }

  char kname[NCAPNAME];
  memset(kname, 0, sizeof(kname));
  if(copyinstr(p, p->pagetable, kname, uname, sizeof(kname)) < 0)
    return EIPC_INVAL;

  if(kname[0] == '\0'){
    memset(p->ipc_caps[cap].name, 0, sizeof(p->ipc_caps[cap].name));
    return EIPC_OK;
  }

  for(int i = 0; i < NOIPC; i++){
    if(i != cap && p->ipc_caps[i].used &&
       strncmp(p->ipc_caps[i].name, kname, NCAPNAME) == 0)
      return EIPC_BUSY;
  }

  memmove(p->ipc_caps[cap].name, kname, sizeof(p->ipc_caps[cap].name));
  return EIPC_OK;
}

uint64
sys_ipc_cap_get_name(void)
{
  int cap, len;
  uint64 ubuf;
  argint(0, &cap);
  argaddr(1, &ubuf);
  argint(2, &len);

  struct proc *p = myproc();
  if(cap < 0 || cap >= NOIPC || !p->ipc_caps[cap].used)
    return EIPC_INVAL;
  if(ubuf == 0 || len <= 0)
    return EIPC_INVAL;

  int n = strlen(p->ipc_caps[cap].name);
  if(len <= n)
    return EIPC_NOSPACE;
  if(copyout(p, p->pagetable, ubuf, p->ipc_caps[cap].name, (uint64)(n + 1)) < 0)
    return EIPC_INVAL;
  return (uint64)n;
}

uint64
sys_ipc_cap_find(void)
{
  uint64 uname;
  argaddr(0, &uname);

  // Reject NULL explicitly because user .text is mapped readable at VA 0x0.
  if(uname == 0)
    return EIPC_INVAL;

  struct proc *p = myproc();
  char kname[NCAPNAME];
  if(copyinstr(p, p->pagetable, kname, uname, sizeof(kname)) < 0)
    return EIPC_INVAL;
  if(kname[0] == '\0')
    return EIPC_INVAL;

  for(int i = 0; i < NOIPC; i++){
    if(p->ipc_caps[i].used &&
       strncmp(p->ipc_caps[i].name, kname, NCAPNAME) == 0)
      return (uint64)i;
  }
  return EIPC_NOENT;
}

uint64
sys_ipc_send(void)
{
  int cap;
  uint64 umsg;
  argint(0, &cap);
  argaddr(1, &umsg);

  if(umsg == 0)
    return EIPC_INVAL;

  struct proc *p = myproc();
  struct ipc_endpoint *ep = 0;
  uint64 badge = 0;
  int rc = lookup_cap(p, cap, CAP_W, &ep, &badge);
  if(rc < 0)
    return rc;

  return do_ipc_send(p, ep, badge, umsg, 0, 0, 0, 0);
}

uint64
sys_ipc_recv(void)
{
  int cap, flags_int;
  uint64 umsg;
  argint(0, &cap);
  argaddr(1, &umsg);
  argint(2, &flags_int);

  uint32 flags = (uint32)flags_int;
  if(umsg == 0 || (flags & ~IPC_RECV_EVENTS_ONLY) != 0)
    return EIPC_INVAL;

  struct proc *p = myproc();
  struct ipc_endpoint *ep = 0;
  int rc = lookup_cap(p, cap, CAP_R, &ep, 0);
  if(rc < 0)
    return rc;

  return do_ipc_recv(p, ep, umsg, flags);
}

uint64
sys_ipc_call(void)
{
  int cap;
  uint64 ureq, uresp;
  argint(0, &cap);
  argaddr(1, &ureq);
  argaddr(2, &uresp);

  if(ureq == 0 || uresp == 0)
    return EIPC_INVAL;

  struct proc *p = myproc();
  struct ipc_endpoint *ep = 0;
  uint64 badge = 0;
  int rc = lookup_cap(p, cap, CAP_W, &ep, &badge);
  if(rc < 0)
    return rc;

  return do_ipc_send(p, ep, badge, ureq, 1, uresp, 0, 0);
}

uint64
sys_ipc_call_grant(void)
{
  int cap, ngrants;
  uint64 ureq, uresp, ugrants;
  argint(0, &cap);
  argaddr(1, &ureq);
  argaddr(2, &uresp);
  argaddr(3, &ugrants);
  argint(4, &ngrants);

  if(ureq == 0 || uresp == 0)
    return EIPC_INVAL;
  if(ngrants < 0 || ngrants > NIPC_GRANTS)
    return EIPC_INVAL;
  if(ngrants > 0 && ugrants == 0)
    return EIPC_INVAL;

  struct proc *p = myproc();
  struct ipc_endpoint *ep = 0;
  uint64 badge = 0;
  int rc = lookup_cap(p, cap, CAP_W, &ep, &badge);
  if(rc < 0)
    return rc;

  return do_ipc_send(p, ep, badge, ureq, 1, uresp, ugrants, ngrants);
}

static int
ipc_validate_grant(const struct ipc_grant *grants, int ngrants,
                   int gslot, int dir, uint64 offset, uint64 len,
                   uint64 *cli_va_out)
{
  if(gslot >= ngrants)
    return EIPC_PERM;
  const struct ipc_grant *g = &grants[gslot];
  uint16 req_flag = (dir == IPC_GRANT_TO_CALLER) ? IPC_GRANT_W : IPC_GRANT_R;
  if((g->flags & req_flag) == 0)
    return EIPC_PERM;
  if(offset > (uint64)g->len || len > (uint64)g->len - offset)
    return EIPC_INVAL;
  *cli_va_out = g->va + offset;
  return EIPC_OK;
}

// Pins grant_in_use across unlocked uvm_copy_between() and wakes drain waiters.
static int
do_ipc_grant_copy(struct proc *self, uint64 rcvid, int gslot, int dir,
                  uint64 offset, uint64 srv_va, uint64 len)
{
  if(rcvid == 0 || gslot < 0 || gslot >= NIPC_GRANTS)
    return EIPC_INVAL;
  if(dir != IPC_GRANT_TO_CALLER && dir != IPC_GRANT_FROM_CALLER)
    return EIPC_INVAL;
  if(len > 0 && (srv_va >= MAXVA || len > MAXVA - srv_va))
    return EIPC_INVAL;

  int is_async = 0;
  int aidx = -1;
  struct proc *caller = 0;
  struct ipc_async_slot *slot = 0;
  uint64 gen = 0;
  int rc = decode_rcvid(rcvid, &is_async, &caller, &aidx, &gen);
  if(rc != EIPC_OK)
    return rc;

  uint64 cli_va = 0;
  if(is_async){
    acquire(&async_lock);
    slot = async_slot_by_idx_locked(aidx);
    if(slot == 0 ||
       slot->state != ASYNC_IN_SERVICE || slot->cancelled ||
       slot->replier != self || slot->caller_gen != gen ||
       slot->caller == 0 || slot->caller == self ||
       READ_ONCE(slot->caller->killed)){
      release(&async_lock);
      return EIPC_DEAD;
    }
    rc = ipc_validate_grant(slot->grants, slot->ngrants, gslot, dir,
                            offset, len, &cli_va);
    if(rc != EIPC_OK || len == 0){
      release(&async_lock);
      return rc;
    }
    caller = slot->caller;
    slot->grant_in_use++;
    release(&async_lock);
  } else {
    if(caller == self)
      return EIPC_DEAD;
    lock_two_procs(self, caller);
    if(caller->state != BLOCKED_REPLY || caller->ipc_replier != self ||
       caller->ipc_caller_gen != gen || caller->killed){
      unlock_two_procs(self, caller);
      return EIPC_DEAD;
    }
    rc = ipc_validate_grant(caller->ipc_grants, caller->ipc_ngrants, gslot,
                            dir, offset, len, &cli_va);
    if(rc != EIPC_OK || len == 0){
      unlock_two_procs(self, caller);
      return rc;
    }
    caller->ipc_grant_in_use++;
    unlock_two_procs(self, caller);
  }

  int copy_rc;
  if(dir == IPC_GRANT_TO_CALLER){
    copy_rc = uvm_copy_between(caller, cli_va, self, srv_va, len);
  } else {
    copy_rc = uvm_copy_between(self, srv_va, caller, cli_va, len);
  }

  int need_wake = 0;
  if(is_async){
    acquire(&async_lock);
    slot->grant_in_use--;
    if(slot->grant_in_use == 0 && slot->cancelled)
      need_wake = async_wake_drain_locked(caller);
    release(&async_lock);
  } else {
    acquire(&caller->lock);
    caller->ipc_grant_in_use--;
    if(caller->ipc_grant_in_use == 0 &&
       caller->state == SLEEPING &&
       caller->chan == &caller->ipc_grant_in_use){
      caller->state = RUNNABLE;
      need_wake = 1;
    }
    release(&caller->lock);
  }
  if(need_wake)
    wakeup_one_idle_cpu();

  if(copy_rc == 0)
    return EIPC_OK;
  return (copy_rc == -2) ? EIPC_DEAD : EIPC_INVAL;
}

uint64
sys_ipc_grant_copy(void)
{
  uint64 rcvid, offset, srv_va, len;
  int gslot, dir;
  argaddr(0, &rcvid);
  argint(1, &gslot);
  argint(2, &dir);
  argaddr(3, &offset);
  argaddr(4, &srv_va);
  argaddr(5, &len);
  return do_ipc_grant_copy(myproc(), rcvid, gslot, dir, offset, srv_va, len);
}

// Mint a derived capability directly into a FROZEN task owned by self (initproc
// or procd), deriving from either self->ipc_caps[src_cap] (when src_rcvid == 0)
// or the synchronous BLOCKED_REPLY caller identified by src_rcvid.
static int
do_ipc_cap_grant(struct proc *self, uint64 src_rcvid, int pid, int src_cap,
                 uint32 new_rights, uint64 badge, uint64 uname)
{
  if(self == 0 || (self->priv.syscall_mask & SYSCALL_BIT(SYS_ipc_cap_grant)) == 0)
    return EIPC_PERM;
  if(pid <= 0)
    return EIPC_INVAL;

  char kname[NCAPNAME];
  memset(kname, 0, sizeof(kname));
  if(uname != 0){
    if(copyinstr(self, self->pagetable, kname, uname, sizeof(kname)) < 0)
      return EIPC_INVAL;
  }

  struct proc *granter = self;
  struct ipc_endpoint *ep = 0;
  uint64 src_badge = 0;
  int pinned_granter = 0;

  if(src_rcvid == 0){
    int rc = lookup_cap(self, src_cap, 0, &ep, &src_badge);
    if(rc < 0)
      return rc;
    rc = check_cap_derive(self->ipc_caps[src_cap].rights, src_badge, new_rights, badge);
    if(rc < 0)
      return rc;
  } else {
    uint64 gen = 0;
    int rc = ipc_resolve_sync_caller(self, src_rcvid, &granter, &gen);
    if(rc < 0)
      return rc;

    lock_two_procs(self, granter);
    if(granter->state != BLOCKED_REPLY || granter->ipc_replier != self ||
       granter->ipc_caller_gen != gen || granter->killed){
      unlock_two_procs(self, granter);
      return EIPC_DEAD;
    }
    rc = lookup_cap(granter, src_cap, 0, &ep, &src_badge);
    if(rc == EIPC_OK)
      rc = check_cap_derive(granter->ipc_caps[src_cap].rights, src_badge, new_rights, badge);
    if(rc < 0){
      unlock_two_procs(self, granter);
      return rc;
    }
    // Pin BLOCKED_REPLY granter across unlocked child resolution/install.
    granter->ipc_grant_in_use++;
    pinned_granter = 1;
    unlock_two_procs(self, granter);
  }

  int result = EIPC_PERM;
  struct proc *child = proc_resolve_owned(self, pid, PSTATE_PRESTART, 1, 0);
  if(child == 0 || child == self || child == granter)
    goto out_unpin;

  // Preserve IPC lock ordering: ep->lock -> child->lock (single proc lock!).
  acquire(&ep->lock);
  acquire(&child->lock);
  if(!proc_is_prestart(child->state) ||
     child->frozen_owner != self || child->killed){
    result = EIPC_PERM;
    goto out_unlock;
  }
  // Re-validate self's source slot under ep->lock before bumping refcounts.
  if(src_rcvid == 0){
    if(!self->ipc_caps[src_cap].used || self->ipc_caps[src_cap].ep != ep ||
       check_cap_derive(self->ipc_caps[src_cap].rights,
                        self->ipc_caps[src_cap].badge,
                        new_rights, badge) != EIPC_OK){
      result = EIPC_PERM;
      goto out_unlock;
    }
  }

  if(kname[0] != '\0'){
    for(int i = 0; i < NOIPC; i++){
      if(child->ipc_caps[i].used &&
         strncmp(child->ipc_caps[i].name, kname, NCAPNAME) == 0){
        result = EIPC_BUSY;
        goto out_unlock;
      }
    }
  }

  int dst_slot = alloc_cap_slot(child);
  if(dst_slot < 0){
    result = EIPC_NOSPACE;
    goto out_unlock;
  }

  if(new_rights & CAP_R){
    if(ep->receiver != 0){
      result = EIPC_BUSY;
      goto out_unlock;
    }
    ep->receiver = child;
    ep->receiver_epoch = alloc_receiver_epoch();
  }

  ep_hold_caps_locked(ep, new_rights);

  child->ipc_caps[dst_slot].used = 1;
  child->ipc_caps[dst_slot].rights = new_rights;
  child->ipc_caps[dst_slot].badge = badge;
  child->ipc_caps[dst_slot].ep = ep;
  memmove(child->ipc_caps[dst_slot].name, kname, sizeof(child->ipc_caps[dst_slot].name));
  result = dst_slot;

out_unlock:
  release(&child->lock);
  release(&ep->lock);

out_unpin:
  if(pinned_granter){
    int need_wake = 0;
    acquire(&granter->lock);
    granter->ipc_grant_in_use--;
    if(granter->ipc_grant_in_use == 0 &&
       granter->state == SLEEPING &&
       granter->chan == &granter->ipc_grant_in_use){
      granter->state = RUNNABLE;
      need_wake = 1;
    }
    release(&granter->lock);
    if(need_wake)
      wakeup_one_idle_cpu();
  }
  return result;
}

uint64
sys_ipc_cap_grant(void)
{
  uint64 src_rcvid, badge, uname;
  int pid, src_cap, rights_int;
  argaddr(0, &src_rcvid);
  argint(1, &pid);
  argint(2, &src_cap);
  argint(3, &rights_int);
  argaddr(4, &badge);
  argaddr(5, &uname);
  return do_ipc_cap_grant(myproc(), src_rcvid, pid, src_cap,
                          (uint32)rights_int, badge, uname);
}

uint64
sys_ipc_reply(void)
{
  uint64 rcvid, ureply;
  argaddr(0, &rcvid);
  argaddr(1, &ureply);
  return do_ipc_reply(myproc(), rcvid, ureply);
}

// Reply (when ureply != 0, ignoring dead caller), then recv with local handoff.
uint64
sys_ipc_reply_recv(void)
{
  int recv_cap, flags_int;
  uint64 rcvid, ureply, unext_req;
  argint(0, &recv_cap);
  argaddr(1, &rcvid);
  argaddr(2, &ureply);
  argaddr(3, &unext_req);
  argint(4, &flags_int);

  uint32 flags = (uint32)flags_int;
  if(unext_req == 0 || (flags & ~IPC_RECV_EVENTS_ONLY) != 0)
    return EIPC_INVAL;

  struct proc *self = myproc();
  struct ipc_endpoint *ep = 0;
  int rc = lookup_cap(self, recv_cap, CAP_R, &ep, 0);
  if(rc < 0)
    return rc;

  struct proc *handoff_peer = 0;
  // Step 1: Reply to caller identified by rcvid if ureply != 0.
  // If that caller already exited/was killed (EIPC_DEAD), keep serving.
  if(ureply != 0){
    rc = do_ipc_reply_inner(self, rcvid, ureply, &handoff_peer);
    if(rc < 0 && rc != EIPC_DEAD)
      return rc;
  } else if(rcvid != 0){
    return EIPC_INVAL;
  }

  // Step 2: Immediately block/receive next incoming message on recv_cap.
  return do_ipc_recv_inner(self, ep, unext_req, flags, handoff_peer);
}

// Returns EIPC_DEAD immediately if no active CAP_R receiver.
uint64
sys_ipc_notify(void)
{
  int cap;
  uint64 bits;
  argint(0, &cap);
  argaddr(1, &bits);

  if(bits == 0)
    return EIPC_INVAL;

  struct proc *p = myproc();
  struct ipc_endpoint *ep = 0;
  int rc = lookup_cap(p, cap, CAP_N, &ep, 0);
  if(rc < 0)
    return rc;

  acquire(&ep->lock);
  // Fail fast whenever no active CAP_R receiver exists, even if CAP_GRANT_R
  // remains held by a supervisor, preserving crash isolation for stateful services.
  if(ep->receiver == 0){
    release(&ep->lock);
    return EIPC_DEAD;
  }
  (void)ep_notify_locked(ep, bits, 0);
  release(&ep->lock);
  return EIPC_OK;
}

static void
async_init_grabbed_locked(struct ipc_async_slot *slot, int id,
                          struct proc *self,
                          struct ipc_endpoint *target_ep,
                          struct ipc_endpoint *reply_ep,
                          uint64 rep_epoch, uint64 cookie,
                          const struct ipc_grant *kgrants, int ngrants,
                          const struct ipc_request_msg *kreq)
{
  memset(slot, 0, sizeof(*slot));
  slot->aidx = id;
  slot->state = ASYNC_PREPARING;
  slot->caller = self;
  slot->target_ep = target_ep;
  slot->reply_ep = reply_ep;
  slot->reply_ep_epoch = rep_epoch;
  slot->cookie = cookie;
  memmove(slot->grants, kgrants, sizeof(slot->grants));
  slot->ngrants = ngrants;
  slot->req_buf = *kreq;
  slot->sq_node.is_async = 1;
  slot->sq_node.obj = slot;
  proc_async_cnt[self->slot]++;
}

static struct ipc_async_slot *
async_try_grab_locked(struct proc *self, int allow_svc_reserve,
                      int *quota_full_out, int *can_grow_out,
                      struct ipc_endpoint *target_ep,
                      struct ipc_endpoint *reply_ep,
                      uint64 rep_epoch, uint64 cookie,
                      const struct ipc_grant *kgrants, int ngrants,
                      const struct ipc_request_msg *kreq)
{
  if(proc_async_cnt[self->slot] >= NIPC_ASYNC_PER_PROC){
    if(quota_full_out)
      *quota_full_out = 1;
    if(can_grow_out)
      *can_grow_out = 0;
    return 0;
  }
  if(quota_full_out)
    *quota_full_out = 0;

  int id = -1;
  struct ipc_async_slot *slot =
    (struct ipc_async_slot *)kpool_alloc_locked(&async_kpool, allow_svc_reserve,
                                                &id, can_grow_out);
  if(slot != 0)
    async_init_grabbed_locked(slot, id, self, target_ep, reply_ep,
                              rep_epoch, cookie, kgrants, ngrants, kreq);
  return slot;
}

static struct ipc_async_slot *
async_alloc_slot(struct proc *self,
                 struct ipc_endpoint *target_ep,
                 struct ipc_endpoint *reply_ep,
                 uint64 rep_epoch, uint64 cookie,
                 const struct ipc_grant *kgrants, int ngrants,
                 const struct ipc_request_msg *kreq)
{
  struct ipc_async_slot *slot = 0;
  int quota_full = 0;
  int can_grow = 0;

  acquire(&async_lock);
  slot = async_try_grab_locked(self, 0, &quota_full, &can_grow,
                               target_ep, reply_ep, rep_epoch, cookie,
                               kgrants, ngrants, kreq);
  release(&async_lock);
  if(slot != 0 || quota_full)
    return slot;

  if(can_grow){
    void *page = kalloc();
    if(page != 0){
      acquire(&async_lock);
      slot = async_try_grab_locked(self, 0, &quota_full, 0,
                                   target_ep, reply_ep, rep_epoch, cookie,
                                   kgrants, ngrants, kreq);
      if(slot == 0 && !quota_full &&
         kpool_install_page_locked(&async_kpool, page) == 0){
        page = 0;
        slot = async_try_grab_locked(self, 0, &quota_full, 0,
                                     target_ep, reply_ep, rep_epoch, cookie,
                                     kgrants, ngrants, kreq);
      }
      release(&async_lock);
      if(page != 0)
        kfree(page);
      if(slot != 0 || quota_full)
        return slot;
    }
  }

  if(proc_has_ipc_oom_reserve(self)){
    acquire(&async_lock);
    slot = async_try_grab_locked(self, 1, &quota_full, 0,
                                 target_ep, reply_ep, rep_epoch, cookie,
                                 kgrants, ngrants, kreq);
    release(&async_lock);
  }
  return slot;
}

// Requires distinct target_cap (CAP_W) and reply_cap (CAP_R); pins both eps
// and reply epoch, rolling back inflight count/slot/pins on any error.
uint64
sys_ipc_acall(void)
{
  int target_cap, reply_cap, ngrants;
  uint64 cookie, ureq, ugrants;
  argint(0, &target_cap);
  argint(1, &reply_cap);
  argaddr(2, &cookie);
  argaddr(3, &ureq);
  argaddr(4, &ugrants);
  argint(5, &ngrants);

  if(ureq == 0 || ngrants < 0 || ngrants > NIPC_GRANTS)
    return EIPC_INVAL;
  if(ngrants > 0 && ugrants == 0)
    return EIPC_INVAL;

  struct proc *self = myproc();
  struct ipc_endpoint *target_ep = 0;
  struct ipc_endpoint *reply_ep = 0;
  uint64 badge = 0;
  int rc = lookup_cap(self, target_cap, CAP_W, &target_ep, &badge);
  if(rc < 0)
    return rc;
  rc = lookup_cap(self, reply_cap, CAP_R, &reply_ep, 0);
  if(rc < 0)
    return rc;
  if(target_ep == reply_ep)
    return EIPC_BUSY;

  struct ipc_grant kgrants[NIPC_GRANTS];
  struct ipc_request_msg kreq;
  rc = ipc_copyin_req_and_grants(self, badge, ureq, ugrants, ngrants,
                                 &kreq, kgrants);
  if(rc != EIPC_OK)
    return rc;

  if(READ_ONCE(self->killed))
    return EIPC_INTR;

  // Pin both endpoints in memory for the full lifetime of the AsyncCall slot.
  ep_pin(target_ep);
  ep_pin(reply_ep);

  // Step 1: Pin current reply_ep epoch and count this in-flight AsyncCall.
  uint64 rep_epoch = 0;
  acquire(&reply_ep->lock);
  if(reply_ep->receiver != self || reply_ep->receiver_epoch == 0){
    release(&reply_ep->lock);
    ep_unpin(reply_ep);
    ep_unpin(target_ep);
    return EIPC_DEAD;
  }
  rep_epoch = reply_ep->receiver_epoch;
  reply_ep->async_inflight_refs++;
  release(&reply_ep->lock);

  // Step 2: Allocate an AsyncCall slot within per-proc quota (dynamic kalloc outside locks).
  struct ipc_async_slot *slot = async_alloc_slot(self, target_ep, reply_ep,
                                                 rep_epoch, cookie,
                                                 kgrants, ngrants, &kreq);
  if(slot == 0){
    acquire(&reply_ep->lock);
    ep_drop_async_ref_locked(reply_ep, rep_epoch);
    ep_wake_dead_queues(reply_ep, 0);
    release(&reply_ep->lock);
    ep_unpin(reply_ep);
    ep_unpin(target_ep);
    return EIPC_BUSY;
  }

  // Step 3: Deliver to target_ep (fast handoff to recv_waiter or enqueue on sendq).
  acquire(&target_ep->lock);
  int err = EIPC_OK;
  if(target_ep->receiver == 0)
    err = EIPC_DEAD;
  else if(target_ep->receiver == self)
    err = EIPC_BUSY;
  else if(ipc_check_topo_locked(self, target_ep) != EIPC_OK)
    err = EIPC_TOPO;

  if(err != EIPC_OK){
    release(&target_ep->lock);
    acquire(&reply_ep->lock);
    acquire(&async_lock);
    ep_drop_async_ref_locked(reply_ep, rep_epoch);
    slot->state = ASYNC_REAPING;
    slot->comp_next = 0;
    release(&async_lock);
    ep_wake_dead_queues(reply_ep, 0);
    release(&reply_ep->lock);
    async_free_reap_list(slot);
    return err;
  }

  struct proc *srv = (!target_ep->recv_events_only)
                       ? take_recv_waiter_locked(target_ep) : 0;
  if(srv != 0){
    acquire(&async_lock);
    acquire(&srv->lock);
    uint64 rcvid = bind_reply_async_locked(srv, slot);
    memset(&srv->ipc_buf, 0, sizeof(srv->ipc_buf));
    srv->ipc_buf.type = IPC_MSG_REQUEST;
    srv->ipc_buf.req = slot->req_buf;
    srv->ipc_buf.req.rcvid = rcvid;
    srv->ipc_wait_ep = 0;
    srv->ipc_ret = EIPC_OK;
    srv->state = RUNNABLE;
    release(&srv->lock);
    release(&async_lock);
    release(&target_ep->lock);
    wakeup_one_idle_cpu();
    return EIPC_OK;
  }

  acquire(&async_lock);
  slot->state = ASYNC_QUEUED;
  release(&async_lock);
  sendq_push_async(target_ep, slot);
  release(&target_ep->lock);
  return EIPC_OK;
}

// Two-phase peek-copyout-pop avoids drops on fault; populates kdone.more.
uint64
sys_ipc_areap(void)
{
  int reply_cap, max_n;
  uint64 uout;
  argint(0, &reply_cap);
  argaddr(1, &uout);
  argint(2, &max_n);

  if(uout == 0 || max_n <= 0)
    return EIPC_INVAL;

  struct proc *self = myproc();
  struct ipc_endpoint *reply_ep = 0;
  int rc = lookup_cap(self, reply_cap, CAP_R, &reply_ep, 0);
  if(rc < 0)
    return rc;

  int reaped = 0;
  while(reaped < max_n){
    struct ipc_async_done kdone;
    memset(&kdone, 0, sizeof(kdone));
    acquire(&reply_ep->lock);
    if(reply_ep->receiver != self){
      release(&reply_ep->lock);
      return (reaped > 0) ? (uint64)reaped : (uint64)EIPC_DEAD;
    }
    struct ipc_async_slot *s = reply_ep->compq_head;
    if(s == 0){
      release(&reply_ep->lock);
      break;
    }
    kdone.cookie = s->cookie;
    kdone.ipc_ret = s->ipc_ret;
    kdone.more = (reply_ep->compq_cnt > 1) ? (reply_ep->compq_cnt - 1) : 0;
    kdone.reply = s->reply_buf;
    release(&reply_ep->lock);

    if(copyout(self, self->pagetable, uout + (uint64)reaped * sizeof(kdone),
               (char *)&kdone, sizeof(kdone)) < 0){
      if(reaped == 0)
        return EIPC_INVAL;
      break;
    }

    struct ipc_async_slot *reap_slot = 0;
    acquire(&reply_ep->lock);
    if(reply_ep->receiver == self && reply_ep->compq_head == s){
      acquire(&async_lock);
      (void)compq_pop_locked(reply_ep);
      s->state = ASYNC_REAPING;
      s->comp_next = 0;
      reap_slot = s;
      release(&async_lock);
      ep_wake_dead_queues(reply_ep, 0);
    }
    release(&reply_ep->lock);
    if(reap_slot != 0)
      async_free_reap_list(reap_slot);
    reaped++;
  }

  return (uint64)reaped;
}
