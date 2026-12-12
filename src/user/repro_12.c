// Repro #12: Nested mount becomes permanently un-unmountable when parent FS daemon crashes.
// Mounting fat32 at /mnt/sub inside ext2 (/mnt) and crashing/restarting ext2d creates
// a circular deadlock in vfs_do_umount():
//   - umount("/mnt/sub") fails because vfs_lookup(/mnt, "sub") fails on restarted ext2d.
//   - umount("/mnt") fails because vfs_has_child_mount() sees /mnt/sub is still mounted.

#include "kernel/types.h"
#include "user/user.h"

int
main(void)
{
  mkdir("/mnt");
  if(mount("ext2", "/mnt", 2) < 0){
    printf("[repro_12] initial mount ext2 failed\n");
    exit(2);
  }
  mkdir("/mnt/sub");
  if(mount("fat32", "/mnt/sub", 3) < 0){
    printf("[repro_12] nested mount fat32 at /mnt/sub failed\n");
    exit(2);
  }

  int old_pid = findpid("ext2d");
  printf("[repro_12] killing parent FS daemon ext2d (pid %d)...\n", old_pid);
  kill(old_pid);

  for(int i = 0; i < 100; i++){
    int p = findpid("ext2d");
    if(p > 0 && p != old_pid)
      break;
    pause(1);
  }
  pause(2);

  int rc_sub = umount("/mnt/sub");
  int rc_mnt = umount("/mnt");
  printf("[repro_12] umount(/mnt/sub)=%d, umount(/mnt)=%d\n", rc_sub, rc_mnt);
  if(rc_sub < 0 && rc_mnt < 0){
    printf("[repro_12] BUG_REPRODUCED: circular unmount deadlock — neither /mnt/sub nor /mnt can ever be unmounted!\n");
    exit(1);
  }
  printf("[repro_12] UNMOUNT_RECOVERED_OK\n");
  exit(0);
}
