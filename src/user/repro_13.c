// Repro #13: xv6fsd in-memory itable[] diverges from disk on aborted WAL transaction.
// Triggering unlink("/victim") while virtio_diskd is dead during init's restart
// backoff causes xv6_log_end() to abort (disk retains /victim with nlink=1 and
// unlink() returns -1), yet xv6fsd leaves target->nlink == 0 in memory!
// Once virtio_diskd restarts, stat("/victim") reports nlink==0 on a live linked
// file (and later FS_OP_FORGET reclaims/destroys the still-linked inode on disk).

#include "kernel/types.h"
#include "include/stat.h"
#include "include/fcntl.h"
#include "user/user.h"

static int
wait_new_blk(int old_pid)
{
  for(int i = 0; i < 100; i++){
    int p = findpid("virtio_diskd");
    if(p > 0 && p != old_pid)
      return p;
    pause(1);
  }
  return -1;
}

int
main(void)
{
  int fd = open("/victim", O_CREATE | O_RDWR | O_TRUNC);
  if(fd < 0){
    printf("[repro_13] create /victim failed\n");
    exit(2);
  }
  write(fd, "LIVE_FILE_DATA", 14);
  // Keep fd open so /victim stays pinned in vfsd/xv6fsd with hot bcache blocks.

  // Kill #1: bump init's svc_crash_streak[SVC_BLK] to 1 and wait for restart.
  int p1 = findpid("virtio_diskd");
  kill(p1);
  int p2 = wait_new_blk(p1);
  if(p2 < 0){
    printf("[repro_13] virtio_diskd failed first restart\n");
    exit(2);
  }
  pause(1);

  // Kill #2: streak=2 -> init pauses 2 ticks before respawning virtio_diskd.
  // During this window, SVC_BLK has recv_refs==0 so WAL commit fails with EIPC_DEAD!
  kill(p2);
  // Wait briefly until old virtio_diskd actually exits (findpid <= 0).
  for(int i = 0; i < 20; i++){
    if(findpid("virtio_diskd") <= 0)
      break;
    pause(1);
  }

  // Attempt unlink("/victim") while virtio_diskd is dead:
  // bcache hits in memory -> target->nlink-- (1->0) -> xv6_log_end() fails -> returns -1!
  int urc = unlink("/victim");
  printf("[repro_13] unlink(/victim) during virtio_diskd outage returned %d\n", urc);

  // Wait for virtio_diskd to come back online.
  int p3 = wait_new_blk(p2);
  if(p3 < 0){
    printf("[repro_13] virtio_diskd failed second restart\n");
    exit(2);
  }
  pause(2);

  struct stat st;
  int src = stat("/victim", &st);
  printf("[repro_13] after recovery: stat(/victim)=%d, nlink=%d, size=%lu\n",
         src, st.nlink, (uint64)st.size);
  close(fd);

  if(urc < 0 && src == 0 && st.nlink == 0){
    printf("[repro_13] BUG_REPRODUCED: unlink() failed (-1) and /victim is still linked, yet xv6fsd itable[] has nlink=0 (diverged from disk)!\n");
    exit(1);
  }

  unlink("/victim");
  printf("[repro_13] ITABLE_CONSISTENT_OK\n");
  exit(0);
}
