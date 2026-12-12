// Repro #04: Neither xv6fsd nor vfsd recovers from a crash despite init restart.
//   repro_04 xv6fsd : kills xv6fsd; init restarts it, but "/" is permanently dead.
//   repro_04 vfsd   : kills vfsd; new vfsd fails FS_OP_MOUNT (xv6fsd mounted==1),
//                     exits(1), and init permanently closes SVC_VFS.

#include "kernel/types.h"
#include "include/fcntl.h"
#include "user/user.h"

static void
test_xv6fsd(void)
{
  int fd = open("/README", O_RDONLY);
  if(fd < 0){
    printf("[repro_04] pre-crash open(/README) failed\n");
    exit(2);
  }
  close(fd);

  int old_pid = findpid("xv6fsd");
  printf("[repro_04] killing xv6fsd (pid %d)...\n", old_pid);
  kill(old_pid);

  int new_pid = -1;
  for(int i = 0; i < 100; i++){
    int p = findpid("xv6fsd");
    if(p > 0 && p != old_pid){
      new_pid = p;
      break;
    }
    pause(1);
  }
  pause(2);
  printf("[repro_04] xv6fsd restarted as pid %d; testing open(/README)...\n", new_pid);
  fd = open("/README", O_RDONLY);
  if(fd < 0){
    printf("[repro_04] BUG_REPRODUCED_XV6FSD: root FS permanently dead after xv6fsd restart (open=-1)\n");
    exit(1);
  }
  close(fd);
  printf("[repro_04] XV6FSD_RECOVERED_OK\n");
  exit(0);
}

static void
test_vfsd(void)
{
  int old_pid = findpid("vfsd");
  printf("[repro_04] killing vfsd (pid %d)...\n", old_pid);
  kill(old_pid);

  // Wait up to 30 ticks for vfsd to respawn with a new PID.
  for(int i = 0; i < 30; i++){
    pause(1);
    int p = findpid("vfsd");
    if(p > 0 && p != old_pid){
      // Check if it stays alive (it exits immediately on FS_OP_MOUNT rejection).
      pause(5);
      if(findpid("vfsd") == p){
        // Re-open stdio or verify via open().
        if(open("/README", O_RDONLY) >= 0){
          printf("[repro_04] VFSD_RECOVERED_OK\n");
          exit(0);
        }
      }
    }
  }
  // Note: vfsd is permanently dead so printf() cannot reach console;
  // exit(1) and let host script confirm vfsd never recovered (no VFSD_RECOVERED_OK).
  exit(1);
}

int
main(int argc, char *argv[])
{
  if(argc >= 2 && strcmp(argv[1], "vfsd") == 0)
    test_vfsd();
  test_xv6fsd();
  exit(0);
}
