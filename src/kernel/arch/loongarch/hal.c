#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "defs.h"
#include "devdrv.h"

#define LA_PCI_VENDOR_ID          0x00U
#define LA_PCI_DEVICE_ID          0x02U
#define LA_PCI_COMMAND            0x04U
#define LA_PCI_SUBCLASS_CLASS     0x0aU
#define LA_PCI_HEADER_TYPE        0x0eU
#define LA_PCI_BAR0               0x10U

#define LA_PCI_CLASS_BRIDGE_HOST  0x0600U

#define LA_PCI_CMD_IO             0x0001U
#define LA_PCI_CMD_MEMORY         0x0002U
#define LA_PCI_CMD_MASTER         0x0004U

struct la_pci_dev {
  int    present;
  uint64 cfg_kva;
  uint64 cfg_pa;
  uint64 bar_pa[6];
  uint64 bar_sz[6];
  uint32 region_mask;
};

static struct la_pci_dev la_pci_devs[NDEV_ID];

static uint64
la_pci_align_up(uint64 v, uint64 align)
{
  return (v + align - 1ULL) & ~(align - 1ULL);
}

// Enumerate PCI Bus 0 once at boot on CPU 0:
//   - Clear PCI_COMMAND before probing BAR masks (TRAP-07).
//   - Allocate non-overlapping physical MMIO windows from PCI_MMIO_BASE with
//     at least 4 KiB (PGSIZE) alignment and stride so no two BARs or PCI
//     functions ever share an MMU page.
//   - Enable I/O + Memory decoding while keeping PCI_COMMAND_MASTER cleared (0)
//     until the owning user-space driver configures DMA rings and calls dev_ctl().
static void
la_pci_init(void)
{
  memset(la_pci_devs, 0, sizeof(la_pci_devs));

  uint64 win_base = PCI_MMIO_BASE & ~DMWIN_UC_MASK;
  uint64 win_limit = win_base + PCI_MMIO_SIZE;
  uint64 next_mmio = win_base;
  uint32 blk_seen = 0;

  for(uint dev = 0; dev < 32; dev++){
    uint64 cfg0 = PCI_ECAM + ((uint64)dev << 15);
    uint16 v0 = *(volatile uint16 *)(cfg0 + LA_PCI_VENDOR_ID);
    if(v0 == 0xffffU || v0 == 0x0000U)
      continue;
    uchar htype0 = *(volatile uchar *)(cfg0 + LA_PCI_HEADER_TYPE);
    uint nfuncs = (htype0 & 0x80U) ? 8U : 1U;

    for(uint fn = 0; fn < nfuncs; fn++){
      uint64 cfg = cfg0 + ((uint64)fn << 12);
      uint16 vendor = *(volatile uint16 *)(cfg + LA_PCI_VENDOR_ID);
      if(vendor == 0xffffU || vendor == 0x0000U)
        continue;
      uchar hdr_type = *(volatile uchar *)(cfg + LA_PCI_HEADER_TYPE);
      if((hdr_type & 0x7fU) != 0x00U)
        continue;
      uint16 sub_class = *(volatile uint16 *)(cfg + LA_PCI_SUBCLASS_CLASS);
      if(sub_class == LA_PCI_CLASS_BRIDGE_HOST)
        continue;

      uint16 device = *(volatile uint16 *)(cfg + LA_PCI_DEVICE_ID);
      volatile uint16 *cmd = (volatile uint16 *)(cfg + LA_PCI_COMMAND);

      // Disable decoding & Bus Master before probing BAR sizes (TRAP-07).
      *cmd = 0;
      io_fence();

      uint64 cur_bar_pa[6];
      uint64 cur_bar_sz[6];
      memset(cur_bar_pa, 0, sizeof(cur_bar_pa));
      memset(cur_bar_sz, 0, sizeof(cur_bar_sz));
      int alloc_failed = 0;

      // Probe 6 BARs via write-all-1s sizing; 64-bit BARs consume two slots.
      for(int i = 0; i < 6; i++){
        uint off = LA_PCI_BAR0 + (uint)i * 4U;
        volatile uint32 *bar_lo = (volatile uint32 *)(cfg + off);
        uint32 old_lo = *bar_lo;

        *bar_lo = 0xffffffffU;
        io_fence();
        uint32 low = *bar_lo;
        *bar_lo = old_lo;
        io_fence();

        if(low == 0 || low == 0xffffffffU)
          continue;
        if((low & 0x1U) != 0)
          continue; // skip I/O space BARs

        int mem_type = (int)((low >> 1) & 0x3U);
        if(mem_type == 0x2){
          if(i + 1 >= 6){
            alloc_failed = 1;
            break;
          }
          volatile uint32 *bar_hi = (volatile uint32 *)(cfg + off + 4U);
          uint32 old_hi = *bar_hi;
          *bar_hi = 0xffffffffU;
          io_fence();
          uint32 high = *bar_hi;
          *bar_hi = old_hi;
          io_fence();

          uint64 mask = ((uint64)high << 32) | (uint64)(low & ~0xfU);
          if(mask == 0){
            i++;
            continue;
          }
          uint64 raw_sz = 0ULL - mask;
          if(raw_sz == 0 || (raw_sz & (raw_sz - 1ULL)) != 0 || raw_sz > PCI_MMIO_SIZE){
            alloc_failed = 1;
            break;
          }
          uint64 alloc_sz = (raw_sz < PGSIZE) ? PGSIZE : PGROUNDUP(raw_sz);
          uint64 addr = la_pci_align_up(next_mmio, alloc_sz);
          if(addr < next_mmio || addr + alloc_sz < addr || addr + alloc_sz > win_limit){
            alloc_failed = 1;
            break;
          }
          next_mmio = addr + alloc_sz;

          *bar_lo = (uint32)addr;
          *bar_hi = (uint32)(addr >> 32);
          io_fence();

          cur_bar_pa[i] = addr;
          cur_bar_sz[i] = raw_sz;
          i++;
        } else if(mem_type == 0x0){
          uint32 mask = low & ~0xfU;
          if(mask == 0)
            continue;
          uint64 raw_sz = (uint64)(uint32)(0U - mask);
          if(raw_sz == 0 || (raw_sz & (raw_sz - 1ULL)) != 0 || raw_sz > PCI_MMIO_SIZE){
            alloc_failed = 1;
            break;
          }
          uint64 alloc_sz = (raw_sz < PGSIZE) ? PGSIZE : PGROUNDUP(raw_sz);
          uint64 addr = la_pci_align_up(next_mmio, alloc_sz);
          if(addr < next_mmio || addr + alloc_sz < addr ||
             addr + alloc_sz > win_limit || addr + alloc_sz > 0x100000000ULL){
            alloc_failed = 1;
            break;
          }
          next_mmio = addr + alloc_sz;

          *bar_lo = (uint32)addr;
          io_fence();

          cur_bar_pa[i] = addr;
          cur_bar_sz[i] = raw_sz;
        }
      }

      if(alloc_failed)
        continue;

      // Enable BAR decoding only; keep PCI_COMMAND_MASTER cleared (0).
      *cmd = (uint16)(LA_PCI_CMD_IO | LA_PCI_CMD_MEMORY);
      io_fence();

      // Bind the first Red Hat/QEMU VirtIO-blk PCI function (legacy 0x1001 or
      // modern 0x1042) to DEV_ID_BLK0, exposing ECAM RO and valid BARs RW.
      if(vendor == 0x1af4U && (device == 0x1001U || device == 0x1042U)){
        if(blk_seen == 0){
          struct la_pci_dev *d = &la_pci_devs[DEV_ID_BLK0];
          d->present = 1;
          d->cfg_kva = cfg;
          d->cfg_pa = cfg & ~DMWIN_UC_MASK;
          d->region_mask = (1U << DEV_REGION_PCI_CFG);
          for(int b = 0; b < 6; b++){
            d->bar_pa[b] = cur_bar_pa[b];
            d->bar_sz[b] = cur_bar_sz[b];
            if(cur_bar_sz[b] > 0)
              d->region_mask |= (1U << (DEV_REGION_BAR0 + b));
          }
        }
        blk_seen++;
      }
    }
  }
}

void
hal_intr_init(void)
{
  apicinit();
  extioiinit();
}

void
hal_dev_init(void)
{
  la_pci_init();
}

// EXTIOI routing is programmed globally.
void
hal_intr_inithart(void)
{
}

uint64
hal_irq_claim(void)
{
  // EXTIOI reports pending interrupts as a bitmask.
  return extioi_claim();
}

void
hal_irq_complete(uint64 irq)
{
  // Clear latched interrupts at both the LS7A PCH-PIC (required for
  // edge-triggered UART0_IRQ as well as virtio-pci) and EXTIOI.
  apic_complete(irq);
  extioi_complete(irq);
}

// Enable upstream (LS7A) before downstream (EXTIOI); disable in reverse order.
void
hal_irq_enable(int irq)
{
  apic_enable_irq(irq);
  extioi_enable_irq(irq);
}

void
hal_irq_disable(int irq)
{
  extioi_disable_irq(irq);
  apic_disable_irq(irq);
}

void
hal_irq_mask_pending(int irq)
{
  if(irq <= 0 || irq >= 64)
    return;
  // Unlike RISC-V PLIC, EXTIOI claim does not mask level-triggered IRQs.
  // Mask at the controllers and clear the latched EXTIOI ISR bit until the
  // user-space driver completes the IRQ via irq_ack().
  extioi_disable_irq(irq);
  apic_disable_irq(irq);
  extioi_complete(1UL << irq);
}

void
hal_irq_complete_on_hart(int hart, int irq, int reenable)
{
  if(irq <= 0 || irq >= 64)
    return;
  uint64 bit = 1UL << irq;
  apic_complete(bit);
  // EXTIOI COREISR is per-core; hal_irq_mask_pending() already cleared the
  // claiming hart's COREISR in irq_dispatch(), so only clear local COREISR.
  if(hart == cpuid())
    extioi_complete(bit);
  if(reenable){
    apic_enable_irq(irq);
    extioi_enable_irq(irq);
  }
}

static int la_ncpus = 1;

// Send action-0 IPI via IOCSR_IPI_SEND (bit 31: wait, bits 25:16: target CPU).
// Bounds-checked against fw_cfg la_ncpus to avoid QEMU loongarch_ipi faults.
void
hal_send_ipi(int cpu)
{
  if(cpu < 0 || cpu >= la_ncpus)
    return;
  io_fence();
  iocsr_writel((1U << 31) | ((uint32)cpu << 16) | 0U,
               LOONGARCH_IOCSR_IPI_SEND);
}

// QEMU fw_cfg MMIO selector is big-endian; 16-bit NB_CPUS payload is little-endian.
#define FW_CFG_DATA       ((volatile uchar *)(FW_CFG_BASE + 0x00))
#define FW_CFG_CTL        ((volatile ushort *)(FW_CFG_BASE + 0x08))
#define FW_CFG_SIGNATURE  0x0000U
#define FW_CFG_NB_CPUS    0x0005U

static inline ushort
bswap16(ushort v)
{
  return (ushort)((v << 8) | (v >> 8));
}

static int
la_detect_ncpus(void)
{
  uchar sig[4];

  // Probe QEMU virt fw_cfg MMIO device for the active -smp CPU count so we
  // never send IOCSR mailbox/IPI writes to non-existent CPUs (which crashes
  // QEMU 8.2's loongarch_ipi controller with a NULL vCPU dereference).
  *FW_CFG_CTL = bswap16(FW_CFG_SIGNATURE);
  io_fence();
  for(int i = 0; i < 4; i++)
    sig[i] = *FW_CFG_DATA;
  if(sig[0] != 'Q' || sig[1] != 'E' || sig[2] != 'M' || sig[3] != 'U')
    return 1;

  *FW_CFG_CTL = bswap16(FW_CFG_NB_CPUS);
  io_fence();
  int lo = *FW_CFG_DATA;
  int hi = *FW_CFG_DATA;
  int ncpus = lo | (hi << 8);
  if(ncpus < 1)
    ncpus = 1;
  if(ncpus > NCPU)
    ncpus = NCPU;
  return ncpus;
}

void
hal_boot_secondary(void)
{
  extern void _entry(void);
  uint64 entry_pa = (uint64)_entry & ~DMWIN_MASK;
  la_ncpus = la_detect_ncpus();

  // QEMU LoongArch virt direct-kernel boot parks secondary CPUs in
  // slave_boot_code waiting for mailbox 0 + IPI action 0.
  // Write the 64-bit physical _entry address into mailbox 0 via two 32-bit
  // MAIL_SEND halves (index 1 = upper 32 bits, index 0 = lower 32 bits).
  for(int cpu = 1; cpu < la_ncpus; cpu++){
    uint64 hi = (1ULL << 31) | (1ULL << 2) | ((uint64)cpu << 16) |
                (entry_pa & 0xffffffff00000000ULL);
    uint64 lo = (1ULL << 31) | (0ULL << 2) | ((uint64)cpu << 16) |
                ((entry_pa & 0xffffffffULL) << 32);
    iocsr_writeq(hi, LOONGARCH_IOCSR_MAIL_SEND);
    iocsr_writeq(lo, LOONGARCH_IOCSR_MAIL_SEND);
    hal_send_ipi(cpu);
  }
}

uint64
hal_early_uart_base(void)
{
  // Accessed through DMWIN1 (DMWIN_UC_MASK, MAT=0 SUC), enabled in entry.S.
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
    if(!la_pci_devs[DEV_ID_BLK0].present)
      return -1;
    out->irq = VIRTIO0_IRQ;
    out->bus_type = DEV_BUS_PCI;
    out->region_mask = la_pci_devs[DEV_ID_BLK0].region_mask;
    out->flags = 0;
    return 0;
  }
  return -1;
}

// UART0 MMIO and PCI BARs are RW; per-function 4 KiB ECAM is RO.
int
hal_dev_region(int dev_id, int region, uint64 *pa, uint64 *size, int *writable)
{
  if(pa == 0 || size == 0 || writable == 0)
    return -1;
  if(dev_id == DEV_ID_UART0 && region == DEV_REGION_MMIO0){
    *pa = UART0 & ~DMWIN_UC_MASK;
    *size = 8;
    *writable = 1;
    return 0;
  }
  if(dev_id == DEV_ID_BLK0){
    const struct la_pci_dev *d = &la_pci_devs[DEV_ID_BLK0];
    if(!d->present)
      return -1;
    if(region == DEV_REGION_PCI_CFG){
      *pa = d->cfg_pa;
      *size = PGSIZE;
      *writable = 0;
      return 0;
    }
    if(region >= DEV_REGION_BAR0 && region <= DEV_REGION_BAR_MAX){
      int r = region - DEV_REGION_BAR0;
      if(d->bar_sz[r] == 0)
        return -1;
      *pa = d->bar_pa[r];
      *size = d->bar_sz[r];
      *writable = 1;
      return 0;
    }
  }
  return -1;
}

int
hal_dev_set_bus_master(int dev_id, int enable)
{
  if(dev_id <= 0 || dev_id >= NDEV_ID)
    return -1;
  const struct la_pci_dev *d = &la_pci_devs[dev_id];
  if(!d->present || d->cfg_kva == 0)
    return -1;

  volatile uint16 *cmd = (volatile uint16 *)(d->cfg_kva + LA_PCI_COMMAND);
  uint16 want = (uint16)(LA_PCI_CMD_IO | LA_PCI_CMD_MEMORY);
  if(enable)
    want |= LA_PCI_CMD_MASTER;
  *cmd = want;
  io_fence();
  uint16 got = *cmd;
  uint16 exp = enable ? (uint16)(LA_PCI_CMD_MEMORY | LA_PCI_CMD_MASTER)
                      : (uint16)LA_PCI_CMD_MEMORY;
  return ((got & (LA_PCI_CMD_MEMORY | LA_PCI_CMD_MASTER)) == exp) ? 0 : -1;
}

// Strip DMWIN0 cached direct-map bits to convert kernel VA to DMA bus PA.
uint64
hal_kva_to_bus_pa(void *kva)
{
  return ((uint64)kva) & ~DMWIN_MASK;
}

// Deterministically halt DMA on `dev_id` in O(1) via the function's static PCI
// ECAM page before releasing device ownership or freeing process memory.
// Non-DMA devices (DEV_ID_UART0) succeed immediately.
// Returns 0 if PCI_COMMAND_MASTER is confirmed cleared, or -1 to fail-stop.
int
hal_dev_quiesce_dma(int dev_id)
{
  if(dev_id == DEV_ID_UART0)
    return 0;
  if(dev_id != DEV_ID_BLK0)
    return -1;

  const struct la_pci_dev *d = &la_pci_devs[DEV_ID_BLK0];
  if(!d->present || d->cfg_kva == 0)
    return 0;

  volatile uint16 *cmd = (volatile uint16 *)(d->cfg_kva + LA_PCI_COMMAND);
  *cmd = (uint16)((*cmd & ~LA_PCI_CMD_MASTER) | LA_PCI_CMD_IO | LA_PCI_CMD_MEMORY);
  io_fence();
  return ((*cmd & LA_PCI_CMD_MASTER) == 0) ? 0 : -1;
}
