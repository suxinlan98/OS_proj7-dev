#ifndef _KERNEL_DEVDRV_H_
#define _KERNEL_DEVDRV_H_

// Logical device identifiers for devinfo() / dev_map() / dev_ctl() / proc_priv::dev_mask.
#define DEV_ID_UART0   1
#define DEV_ID_BLK0    2
#define NDEV_ID        3

// Bus / transport type reported in dev_info.bus_type.
#define DEV_BUS_MMIO   0
#define DEV_BUS_PCI    1

// Logical device region indices for dev_map(dev_id, region, &size_out) and
// bit positions in dev_info.region_mask.
#define DEV_REGION_MMIO0    0
#define DEV_REGION_BAR0     0
#define DEV_REGION_BAR_MAX  5
#define DEV_REGION_PCI_CFG  6
#define DEV_MAX_REGIONS     7

// Device hardware control commands for dev_ctl(dev_id, cmd, arg).
#define DEV_CTL_SET_BUS_MASTER  1

// Pure logical device descriptor returned by devinfo() (exposes zero physical addresses).
struct dev_info {
  int    irq;         // Hardware IRQ number for irq_bind()
  uint32 bus_type;    // DEV_BUS_MMIO or DEV_BUS_PCI
  uint32 region_mask; // Bitmask (1U << region) of mappable logical regions
  uint32 flags;       // Reserved transport flags (0)
};

_Static_assert(sizeof(struct dev_info) == 16, "dev_info must be 16 bytes");

#endif // _KERNEL_DEVDRV_H_
