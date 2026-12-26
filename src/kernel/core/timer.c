// SPDX-License-Identifier: BSD-2-Clause
//
// Monotonic 64-bit tick counter and single-target deadline notification
// mechanism for the user-space timer daemon (timerd).
//
// Lock ordering:
//   timer_lock -> ep->lock (never acquire timer_lock while holding ep->lock or p->lock)
//

#include "types.h"
#include "param.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "syscall.h"
#include "defs.h"

static struct spinlock timer_lock;
static uint64 ticks64;
static struct ipc_endpoint *timer_ep;
static uint64 timer_ep_gen;
static uint64 timer_bit;
static uint64 timer_deadline;

void
timer_init(void)
{
  initlock(&timer_lock, "timer");
  ticks64 = 0;
  timer_ep = 0;
  timer_ep_gen = 0;
  timer_bit = 0;
  timer_deadline = ~0ULL;
}

// Called from CPU 0 clockintr() in timer interrupt context.
// Advances ticks64 in O(1) with zero proc-table wakeup scan and delivers a
// one-shot IPC notification when the armed deadline is reached.
void
timer_tick(void)
{
  acquire(&timer_lock);
  uint64 now = ++ticks64;
  if(timer_ep != 0 && timer_deadline != ~0ULL && now >= timer_deadline){
    timer_deadline = ~0ULL;
    ipc_ep_notify(timer_ep, timer_ep_gen, timer_bit);
  }
  release(&timer_lock);
}

uint
timer_uptime(void)
{
  uint xticks;
  acquire(&timer_lock);
  xticks = (uint)ticks64;
  release(&timer_lock);
  return xticks;
}

// Called from ipc.c (ipc_close_slot / ep_reset_receiver_image) after releasing
// ep->lock while ep remains memory-pinned via ep_pin().
void
timer_unbind_ep(struct ipc_endpoint *ep, uint64 ep_gen)
{
  if(ep == 0 || ep_gen == 0)
    return;
  acquire(&timer_lock);
  if(timer_ep == ep && timer_ep_gen == ep_gen){
    timer_ep = 0;
    timer_ep_gen = 0;
    timer_bit = 0;
    timer_deadline = ~0ULL;
  }
  release(&timer_lock);
}

long
ktimer_ctl(int cap, uint64 bit, uint64 deadline)
{
  struct proc *p = myproc();
  if(p == 0 || (p->priv.syscall_mask & SYSCALL_BIT(SYS_timer_ctl)) == 0)
    return EIPC_PERM;
  if(cap < 0 || bit == 0)
    return EIPC_INVAL;

  struct ipc_endpoint *ep = 0;
  uint64 ep_gen = 0;
  int rc = ipc_cap_resolve(p, cap, CAP_R, &ep, &ep_gen, 0);
  if(rc < 0)
    return rc;

  acquire(&timer_lock);
  if(timer_ep != ep || timer_ep_gen != ep_gen){
    if(timer_ep != 0 && ipc_ep_epoch_alive(timer_ep, timer_ep_gen)){
      release(&timer_lock);
      return EIPC_BUSY;
    }
    rc = ipc_ep_attach_ksource(ep, ep_gen);
    if(rc < 0){
      release(&timer_lock);
      return rc;
    }
    timer_ep = ep;
    timer_ep_gen = ep_gen;
  }

  timer_bit = bit;
  uint64 now = ticks64;
  if(deadline != ~0ULL && deadline <= now){
    timer_deadline = ~0ULL;
    ipc_ep_notify(timer_ep, timer_ep_gen, timer_bit);
  } else {
    timer_deadline = deadline;
  }
  release(&timer_lock);

  return (long)now;
}

uint64
sys_timer_ctl(void)
{
  int cap;
  uint64 bit, deadline;
  argint(0, &cap);
  argaddr(1, &bit);
  argaddr(2, &deadline);
  return (uint64)ktimer_ctl(cap, bit, deadline);
}
