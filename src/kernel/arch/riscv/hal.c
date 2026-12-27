// SPDX-License-Identifier: BSD-2-Clause
#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "defs.h"
#include "devdrv.h"

void
hal_intr_init(void)
{
  plicinit();
}

void
hal_dev_init(void)
{
  // Static MMIO platform devices on RISC-V QEMU virt require no bus enumeration.
}

void
hal_intr_inithart(void)
{
  plicinithart();
}

uint64
hal_irq_claim(void)
{
  return (uint64)plic_claim();
}

void
hal_irq_complete(uint64 irq)
{
  plic_complete((int)irq);
}

void
hal_irq_enable(int irq)
{
  plic_enable_irq(irq);
}

void
hal_irq_disable(int irq)
{
  plic_disable_irq(irq);
}

void
hal_irq_mask_pending(int irq)
{
  // RISC-V PLIC claim() already suppresses further delivery of this IRQ
  // until plic_complete_on_hart() is called.
  (void)irq;
}

// PLIC completion implicitly unmasks delivery, so reenable is unused.
void
hal_irq_complete_on_hart(int hart, int irq, int reenable)
{
  (void)reenable;
  plic_complete_on_hart(hart, irq);
}

// Triggers M-mode MSIP; ipi_mvec relays to S-mode SSIP to wake wfi.
void
hal_send_ipi(int cpu)
{
  if(cpu < 0 || cpu >= NCPU)
    return;
  io_fence();
  *(volatile uint32*)CLINT_MSIP(cpu) = 1;
}

void
hal_boot_secondary(void)
{
  // QEMU RISC-V virt boots all harts directly into _entry.
}

uint64
hal_early_uart_base(void)
{
  return UART0;
}

int
hal_dev_info(int dev_id, struct dev_info *out)
{
  if(out == 0)
    return -1;
  memset(out, 0, sizeof(*out));
  if(dev_id == DEV_ID_UART0){
    out->irq = UART0_IRQ;
    out->bus_type = DEV_BUS_MMIO;
    out->region_mask = (1U << DEV_REGION_MMIO0);
    out->flags = 0;
    return 0;
  }
  if(dev_id == DEV_ID_BLK0){
    out->irq = VIRTIO0_IRQ;
    out->bus_type = DEV_BUS_MMIO;
    out->region_mask = (1U << DEV_REGION_MMIO0);
    out->flags = 0;
    return 0;
  }
  return -1;
}

int
hal_dev_region(int dev_id, int region, uint64 *pa, uint64 *size, int *writable)
{
  if(pa == 0 || size == 0 || writable == 0)
    return -1;
  if(dev_id == DEV_ID_UART0 && region == DEV_REGION_MMIO0){
    *pa = UART0;
    *size = 8;
    *writable = 1;
    return 0;
  }
  if(dev_id == DEV_ID_BLK0 && region == DEV_REGION_MMIO0){
    *pa = VIRTIO0;
    *size = PGSIZE;
    *writable = 1;
    return 0;
  }
  return -1;
}

// No PCI Bus Master gating on MMIO-only RISC-V QEMU virt.
int
hal_dev_set_bus_master(int dev_id, int enable)
{
  (void)dev_id;
  (void)enable;
  return -1;
}

// Identity-mapped kernel VA == DMA bus PA on RISC-V.
uint64
hal_kva_to_bus_pa(void *kva)
{
  return (uint64)kva;
}

// Deterministically halt DMA on `dev_id` before releasing device ownership or
// freeing process memory. Non-DMA devices (DEV_ID_UART0) succeed immediately.
// Returns 0 if hardware DMA is confirmed quiesced, or -1 if quiescence cannot
// be verified (caller must permanently fail-stop `dev_id` in claimed_devs).
int
hal_dev_quiesce_dma(int dev_id)
{
  if(dev_id == DEV_ID_UART0)
    return 0;
  if(dev_id != DEV_ID_BLK0)
    return -1;

  volatile uint32 *magic = (volatile uint32 *)(VIRTIO0 + 0x000);
  volatile uint32 *status = (volatile uint32 *)(VIRTIO0 + 0x070);
  if(*magic != 0x74726976U)
    return 0;
  *status = 0;
  io_fence();
  return (*status == 0) ? 0 : -1;
}
