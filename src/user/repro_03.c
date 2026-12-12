// Repro #03: On LoongArch PCI, restarting virtio_diskd enables PCI_CMD_MASTER
// in init_pci_transport() before pmem_alloc() and before vt_set_status(0)
// resets the VirtIO device — while device_status is still DRIVER_OK (0x7) and
// queue_desc still points to freed/reallocated physical RAM!

#include "kernel/types.h"
#include "user/user.h"

int
main(void)
{
  int old_pid = findpid("virtio_diskd");
  if(old_pid <= 0){
    printf("[repro_03] virtio_diskd not found\n");
    exit(1);
  }
  printf("[repro_03] killing virtio_diskd (pid %d) to trigger PCI restart...\n", old_pid);
  kill(old_pid);
  for(int i = 0; i < 100; i++){
    int cur = findpid("virtio_diskd");
    if(cur > 0 && cur != old_pid){
      pause(2);
      printf("[repro_03] virtio_diskd restarted as pid %d\n", cur);
      exit(0);
    }
    pause(1);
  }
  printf("[repro_03] virtio_diskd failed to restart\n");
  exit(1);
}
