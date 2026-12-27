// SPDX-License-Identifier: BSD-2-Clause
//
// Security verification for user-space logical device MMIO mapping & control
// (dev_map / dev_unmap / devinfo / dev_ctl).
// Because SYSCALL_MASK_DEV and per-device dev_mask are restricted to drivers
// granted exclusive ownership via proc_set_priv() (XV6-SEC-001), an ordinary
// shell-launched process must be denied across all device regions and controls.
//

#include "kernel/include/types.h"
#include "include/stat.h"
#include "kernel/include/devdrv.h"
#include "kernel/include/syscall.h"
#include "abi/pm_abi.h"
#include "user/lib/user.h"

static void
fail(const char *msg)
{
  printf("dvmmaptest: FAIL: %s\n", msg);
  exit(1);
}

int
main(void)
{
  struct dev_info uart_info, blk_info;
  memset(&uart_info, 0, sizeof(uart_info));
  memset(&blk_info, 0, sizeof(blk_info));
  if(devinfo(DEV_ID_UART0, &uart_info) != -1)
    fail("unprivileged devinfo(DEV_ID_UART0) unexpectedly succeeded");
  if(devinfo(DEV_ID_BLK0, &blk_info) != -1)
    fail("unprivileged devinfo(DEV_ID_BLK0) unexpectedly succeeded");
  if(uart_info.irq != 0 || uart_info.region_mask != 0 ||
     blk_info.irq != 0 || blk_info.region_mask != 0)
    fail("rejected devinfo() leaked device metadata");

  struct proc_priv priv;
  memset(&priv, 0, sizeof(priv));
  priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_DEV;
  priv.dev_mask = (1U << DEV_ID_UART0);
  if(proc_set_priv(getpid(), &priv) != -1)
    fail("unprivileged proc_set_priv(DEV_ID_UART0) unexpectedly succeeded");
  priv.dev_mask = (1U << DEV_ID_BLK0);
  if(proc_set_priv(getpid(), &priv) != -1)
    fail("unprivileged proc_set_priv(DEV_ID_BLK0) unexpectedly succeeded");
  if(proc_set_priv(getpid(), 0) != -1)
    fail("unprivileged proc_set_priv(NULL) unexpectedly succeeded");

  // Unprivileged processes must be rejected for every device ID and region index.
  uint64 sz = 0;
  for(int r = -1; r <= DEV_MAX_REGIONS; r++){
    if(dev_map(DEV_ID_UART0, r, &sz) != MAP_FAILED)
      fail("unprivileged dev_map(DEV_ID_UART0) unexpectedly succeeded");
    if(dev_map(DEV_ID_BLK0, r, &sz) != MAP_FAILED)
      fail("unprivileged dev_map(DEV_ID_BLK0) unexpectedly succeeded");
  }
  if(sz != 0)
    fail("rejected dev_map() modified size_out");

  // Unmapping and device bus-master control must also fail.
  if(dev_unmap(0) != -1 || dev_unmap(0x3fc0000000UL) != -1)
    fail("unprivileged dev_unmap unexpectedly succeeded");
  if(dev_ctl(DEV_ID_BLK0, DEV_CTL_SET_BUS_MASTER, 0) != -1 ||
     dev_ctl(DEV_ID_BLK0, DEV_CTL_SET_BUS_MASTER, 1) != -1)
    fail("unprivileged dev_ctl unexpectedly succeeded");

  printf("dvmmaptest: ALL_OK\n");
  exit(0);
}
