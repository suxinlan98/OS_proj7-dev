// SPDX-License-Identifier: BSD-2-Clause
//
// User-space logical device MMIO mapping & control subsystem
// (dev_map / dev_unmap / devinfo / dev_ctl).
//
// Maps HAL-resolved `(dev_id, region)` windows for exclusively authorized
// driver processes (`p->priv.dev_mask`) into a dedicated high virtual address
// window [DEV_MMIO_BASE, DEV_MMIO_TOP) above p->sz and below TRAPFRAME so
// uvmfree()/uvmcopy() never touch MMIO physical addresses and zero raw
// physical MMIO addresses are ever exposed to user space.
//

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "devdrv.h"
#include "defs.h"

extern struct proc *initproc;

_Static_assert(NDEV_ID <= 32, "NDEV_ID must fit in uint32 dev_mask");

int
dev_delegatable(int dev_id)
{
  return dev_id == DEV_ID_UART0 || dev_id == DEV_ID_BLK0;
}

void
devmap_init(struct proc *p)
{
  memset(p->devmaps, 0, sizeof(p->devmaps));
}

// Unmap MMIO windows without freeing physical MMIO addresses.
void
devmap_cleanup(struct proc *p, pagetable_t pt)
{
  for(int i = 0; i < NDEVMAP; i++){
    if(p->devmaps[i].valid){
      if(pt != 0)
        uvmunmap(p, pt, p->devmaps[i].va, p->devmaps[i].npages, 0);
      memset(&p->devmaps[i], 0, sizeof(p->devmaps[i]));
    }
  }
}

// Quiesce hardware DMA on each owned device in p->priv.dev_mask while p still
// holds exclusive device ownership (strictly before freeing process memory or
// releasing p->priv). Returns the bitmask of owned devices where DMA
// quiescence failed (< 0); caller must permanently retain those bits in
// claimed_devs to fail-stop broken hardware devices.
uint32
devmap_exit_cleanup(struct proc *p)
{
  if(p == 0 || p->priv.dev_mask == 0)
    return 0;

  uint32 mask = p->priv.dev_mask;
  uint32 failed = 0;
  for(int dev_id = 0; dev_id < 32; dev_id++){
    uint32 bit = 1U << (uint)dev_id;
    if((mask & bit) != 0 && hal_dev_quiesce_dma(dev_id) < 0)
      failed |= bit;
  }
  return failed;
}

int
proc_dev_authorized(struct proc *p, int dev_id)
{
  return p != 0 && dev_delegatable(dev_id) &&
         ((p->priv.dev_mask & (1U << dev_id)) != 0);
}

// Allocate a non-overlapping virtual range [va, va + map_sz) inside
// [DEV_MMIO_BASE, DEV_MMIO_TOP), leaving one unmapped guard page after
// each mapping.
// Fast path: bump right after the highest active mapping's end.
// Slow path: if the bump watermark reaches DEV_MMIO_TOP due to earlier
// unmapped holes, scan from DEV_MMIO_BASE to reuse a free hole.
static int
devmap_alloc_va(struct proc *p, uint64 map_sz, uint64 *out_va)
{
  uint64 cand = DEV_MMIO_BASE;
  for(int i = 0; i < NDEVMAP; i++){
    if(p->devmaps[i].valid){
      uint64 end = p->devmaps[i].va + (p->devmaps[i].npages + 1) * PGSIZE;
      if(end > cand)
        cand = end;
    }
  }
  if(cand >= DEV_MMIO_BASE && cand + map_sz >= cand && cand + map_sz <= DEV_MMIO_TOP){
    *out_va = cand;
    return 0;
  }

  cand = DEV_MMIO_BASE;
  for(int iter = 0; iter <= NDEVMAP; iter++){
    if(cand < DEV_MMIO_BASE || cand + map_sz < cand || cand + map_sz > DEV_MMIO_TOP)
      return -1;

    int conflict = 0;
    uint64 cand_end = cand + map_sz;
    for(int i = 0; i < NDEVMAP; i++){
      struct devmap *dm = &p->devmaps[i];
      if(!dm->valid)
        continue;
      uint64 dm_start = dm->va;
      uint64 dm_end = dm->va + (dm->npages + 1) * PGSIZE; // include 1 guard page
      if(cand < dm_end && cand_end + PGSIZE > dm_start){
        cand = dm_end;
        conflict = 1;
        break;
      }
    }
    if(!conflict){
      *out_va = cand;
      return 0;
    }
  }
  return -1;
}

// Guarded slot in [DEV_MMIO_BASE, DEV_MMIO_TOP); rolls back on size_out fault.
uint64
sys_dev_map(void)
{
  int dev_id, region;
  uint64 size_out;
  argint(0, &dev_id);
  argint(1, &region);
  argaddr(2, &size_out);

  struct proc *p = myproc();
  if(!proc_dev_authorized(p, dev_id))
    return (uint64)-1;
  if(region < 0 || region >= DEV_MAX_REGIONS)
    return (uint64)-1;

  uint64 pa = 0, size = 0;
  int writable = 0;
  if(hal_dev_region(dev_id, region, &pa, &size, &writable) < 0)
    return (uint64)-1;
  if(size == 0 || pa + size < pa)
    return (uint64)-1;

  uint64 pa_base = PGROUNDDOWN(pa);
  uint64 off = pa - pa_base;
  if(off + size < size || off + size > DEV_MMIO_SIZE)
    return (uint64)-1;

  uint64 map_sz = PGROUNDUP(off + size);
  if(map_sz == 0 || map_sz > DEV_MMIO_SIZE)
    return (uint64)-1;
  uint64 npages = map_sz / PGSIZE;

  acquire(&p->mm_lock);
  int slot = -1;
  for(int i = 0; i < NDEVMAP; i++){
    if(!p->devmaps[i].valid){
      slot = i;
      break;
    }
  }
  if(slot < 0){
    release(&p->mm_lock);
    return (uint64)-1;
  }

  uint64 va_base = 0;
  if(devmap_alloc_va(p, map_sz, &va_base) < 0){
    release(&p->mm_lock);
    return (uint64)-1;
  }

  if(uvmmap_dev(p, p->pagetable, va_base, pa_base, map_sz, writable) < 0){
    release(&p->mm_lock);
    return (uint64)-1;
  }

  p->devmaps[slot].va = va_base;
  p->devmaps[slot].pa = pa_base;
  p->devmaps[slot].npages = npages;
  p->devmaps[slot].off = off;
  p->devmaps[slot].size = size;
  p->devmaps[slot].valid = 1;
  release(&p->mm_lock);

  if(size_out != 0 &&
     copyout(p, p->pagetable, size_out, (char *)&size, sizeof(size)) < 0){
    acquire(&p->mm_lock);
    if(p->devmaps[slot].valid && p->devmaps[slot].va == va_base){
      uvmunmap(p, p->pagetable, p->devmaps[slot].va, p->devmaps[slot].npages, 0);
      memset(&p->devmaps[slot], 0, sizeof(p->devmaps[slot]));
    }
    release(&p->mm_lock);
    return (uint64)-1;
  }

  return va_base + off;
}

// Accepts either returned va + off or page base va.
uint64
sys_dev_unmap(void)
{
  uint64 va;
  argaddr(0, &va);

  if(va < DEV_MMIO_BASE || va >= DEV_MMIO_TOP)
    return (uint64)-1;

  struct proc *p = myproc();
  if(p == 0 || p->priv.dev_mask == 0)
    return (uint64)-1;

  acquire(&p->mm_lock);
  for(int i = 0; i < NDEVMAP; i++){
    struct devmap *dm = &p->devmaps[i];
    if(!dm->valid)
      continue;
    if(va == dm->va + dm->off || va == dm->va){
      uvmunmap(p, p->pagetable, dm->va, dm->npages, 0);
      memset(dm, 0, sizeof(*dm));
      release(&p->mm_lock);
      return 0;
    }
  }
  release(&p->mm_lock);

  return (uint64)-1;
}

uint64
sys_devinfo(void)
{
  int dev_id;
  uint64 out_va;
  argint(0, &dev_id);
  argaddr(1, &out_va);

  struct proc *p = myproc();
  if(p == 0 || (p != initproc && !proc_dev_authorized(p, dev_id)))
    return (uint64)-1;

  if(out_va == 0)
    return (uint64)-1;

  struct dev_info info;
  if(hal_dev_info(dev_id, &info) < 0)
    return (uint64)-1;

  if(copyout(p, p->pagetable, out_va, (char *)&info, sizeof(info)) < 0)
    return (uint64)-1;
  return 0;
}

uint64
sys_dev_ctl(void)
{
  int dev_id, cmd;
  uint64 arg;
  argint(0, &dev_id);
  argint(1, &cmd);
  argaddr(2, &arg);

  struct proc *p = myproc();
  if(!proc_dev_authorized(p, dev_id))
    return (uint64)-1;

  if(cmd == DEV_CTL_SET_BUS_MASTER){
    if(arg > 1ULL)
      return (uint64)-1;
    return (uint64)(long)hal_dev_set_bus_master(dev_id, (int)arg);
  }

  return (uint64)-1;
}
