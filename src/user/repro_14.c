// Repro #14: ext2d conflates indirect-block I/O errors (0) with sparse holes
// (returning fake zero-filled bytes with success instead of -1) and swallows
// all disk I/O errors during O_TRUNC / FS_OP_TRUNC.

#include "kernel/types.h"
#include "include/fcntl.h"
#include "user/user.h"

static char buf[1024];

int
main(void)
{
  mkdir("/mnt");
  if(mount("ext2", "/mnt", 2) < 0){
    printf("[repro_14] mount ext2 failed\n");
    exit(2);
  }

  // Create a 16 KiB file filled with 'Z' (> 12 direct blocks, so offset 12288+ uses indirect block).
  int fd = open("/mnt/indfile", O_CREATE | O_WRONLY | O_TRUNC);
  if(fd < 0){
    printf("[repro_14] create /mnt/indfile failed\n");
    exit(2);
  }
  memset(buf, 'Z', sizeof(buf));
  for(int i = 0; i < 16; i++){
    if(write(fd, buf, sizeof(buf)) != sizeof(buf)){
      printf("[repro_14] write /mnt/indfile failed\n");
      exit(2);
    }
  }
  close(fd);

  // Create /mnt/truncme with real content.
  int tfd = open("/mnt/truncme", O_CREATE | O_WRONLY | O_TRUNC);
  if(tfd < 0){
    printf("[repro_14] create /mnt/truncme failed\n");
    exit(2);
  }
  write(tfd, "KEEP_ME_DATA", 12);
  close(tfd);

  // Open /mnt/indfile and advance offset to 12288 (start of indirect block).
  int rfd = open("/mnt/indfile", O_RDONLY);
  if(rfd < 0){
    printf("[repro_14] open /mnt/indfile failed\n");
    exit(2);
  }
  for(int i = 0; i < 12; i++)
    read(rfd, buf, sizeof(buf));

  // Evict ext2d's bcache (NBUF=64) by writing & reading a 72 KiB evictor file
  // so indfile's indirect block is guaranteed evicted from ext2d's bcache.
  int efd = open("/mnt/evict", O_CREATE | O_WRONLY | O_TRUNC);
  if(efd >= 0){
    memset(buf, 'E', sizeof(buf));
    for(int i = 0; i < 72; i++)
      write(efd, buf, sizeof(buf));
    close(efd);
  }
  int bfd = open("/mnt/evict", O_RDONLY);
  if(bfd >= 0){
    for(int i = 0; i < 72; i++)
      read(bfd, buf, sizeof(buf));
    close(bfd);
  }

  // Keep /mnt/truncme hot in vfsd's vnode cache & ext2d's root dir block.
  int kfd = open("/mnt/truncme", O_RDONLY);

  // Crash-loop virtio_diskd (>5 kills in 50 ticks) so SVC_BLK closes permanently.
  printf("[repro_14] crash-looping virtio_diskd so all block I/O returns EIPC_DEAD...\n");
  int kills = 0;
  int last_pid = -1;
  for(int t = 0; t < 90 && kills < 7; t++){
    int p = findpid("virtio_diskd");
    if(p > 0 && p != last_pid){
      kill(p);
      last_pid = p;
      kills++;
    }
    pause(1);
  }
  int absent = 0;
  for(int t = 0; t < 80 && absent < 15; t++){
    if(findpid("virtio_diskd") <= 0)
      absent++;
    else
      absent = 0;
    pause(1);
  }

  int failed = 0;

  // (A) Read indirect block from rfd while virtio_diskd is permanently dead.
  memset(buf, 0xAA, 512);
  int rrc = read(rfd, buf, 512);
  if(rrc > 0){
    int all_zero = 1;
    for(int i = 0; i < rrc; i++){
      if(buf[i] != 0){
        all_zero = 0;
        break;
      }
    }
    if(all_zero){
      printf("[repro_14] BUG_REPRODUCED_ZERO_READ: indirect-block I/O error returned %d zero bytes as fake success!\n",
             rrc);
      failed = 1;
    }
  }

  // (B) O_TRUNC on /mnt/truncme while virtio_diskd is permanently dead.
  int ofd = open("/mnt/truncme", O_WRONLY | O_TRUNC);
  if(ofd >= 0){
    printf("[repro_14] BUG_REPRODUCED_TRUNC: open(O_TRUNC) succeeded (fd=%d) while virtio_diskd permanently dead!\n",
           ofd);
    close(ofd);
    failed = 1;
  }

  if(kfd >= 0) close(kfd);
  close(rfd);
  if(failed)
    exit(1);
  printf("[repro_14] IO_ERRORS_REPORTED_HONESTLY\n");
  exit(0);
}
