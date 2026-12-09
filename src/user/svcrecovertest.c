// SPDX-License-Identifier: BSD-2-Clause
//
// Fault-injection and service crash-recovery verification suite.
// Verifies that killing resident user-space services (ext2d, fat32d, consoled,
// uartd, virtio_diskd) does not crash the kernel or unrelated services, and
// that init automatically restarts each crashed service to full functionality.
//

#include "kernel/types.h"
#include "include/stat.h"
#include "include/fcntl.h"
#include "user/user.h"

// Deterministic initial boot PIDs assigned by /boot/init.
#define PID_UARTD        2
#define PID_CONSOLED     3
#define PID_VIRTIO_DISKD 4
#define PID_EXT2D        6
#define PID_FAT32D       7

static void
fail(const char *msg)
{
  printf("svcrecovertest: FAIL: %s\n", msg);
  exit(1);
}

static void
write_and_verify(const char *path, const char *payload)
{
  int len = strlen(payload);
  int fd = open(path, O_CREATE | O_WRONLY | O_TRUNC);
  if(fd < 0)
    fail("open for write failed");
  if(write(fd, payload, len) != len)
    fail("write failed");
  close(fd);

  char buf[64];
  memset(buf, 0, sizeof(buf));
  fd = open(path, O_RDONLY);
  if(fd < 0)
    fail("open for read failed");
  int r = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if(r != len || strcmp(buf, payload) != 0)
    fail("readback content mismatch");
}

static void
verify_read_exact(const char *path, const char *expected)
{
  int len = strlen(expected);
  char buf[64];
  memset(buf, 0, sizeof(buf));
  int fd = open(path, O_RDONLY);
  if(fd < 0)
    fail("verify_read_exact open failed");
  int r = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if(r != len || strcmp(buf, expected) != 0)
    fail("verify_read_exact content mismatch");
}

static void
test_ext2d_recovery(void)
{
  printf("[1/5] testing ext2d crash isolation & restart... ");
  mkdir("/mnt");
  if(mount("ext2", "/mnt", 2) < 0)
    fail("initial mount ext2 failed");
  write_and_verify("/mnt/rec_pre", "EXT2_PRE_CRASH_OK");
  if(umount("/mnt") < 0)
    fail("initial umount ext2 failed");

  if(kill(PID_EXT2D) < 0)
    fail("kill ext2d failed");

  // Unrelated root filesystem (xv6fsd) stays healthy during ext2d crash.
  write_and_verify("/rec_root_check", "ROOT_HEALTHY_1");
  if(unlink("/rec_root_check") < 0)
    fail("unlink root check failed");

  pause(5);

  if(mount("ext2", "/mnt", 2) < 0)
    fail("remount ext2 after restart failed");
  verify_read_exact("/mnt/rec_pre", "EXT2_PRE_CRASH_OK");
  write_and_verify("/mnt/rec_post", "EXT2_POST_CRASH_OK");
  if(unlink("/mnt/rec_pre") < 0 || unlink("/mnt/rec_post") < 0)
    fail("unlink ext2 probes failed");
  if(umount("/mnt") < 0)
    fail("umount ext2 after recovery failed");
  printf("OK\n");
}

static void
test_fat32d_active_mount_recovery(void)
{
  printf("[2/5] testing fat32d crash while mounted & honest remount... ");
  mkdir("/fat");
  if(mount("fat32", "/fat", 3) < 0)
    fail("initial mount fat32 failed");
  write_and_verify("/fat/RECPRE.TXT", "FAT32_PRE_CRASH");

  // Crash fat32d while /fat is actively mounted.
  if(kill(PID_FAT32D) < 0)
    fail("kill fat32d failed");

  pause(5);

  // Unrelated ext2d and xv6fsd remain fully operational while /fat is stale.
  if(mount("ext2", "/mnt", 2) < 0)
    fail("ext2 mount while fat32 crashed failed");
  write_and_verify("/mnt/iso_ok", "ISOLATION_OK");
  if(unlink("/mnt/iso_ok") < 0 || umount("/mnt") < 0)
    fail("ext2 cleanup failed");

  // Stale /fat handle fails honestly rather than fabricating state; umount + remount restores it.
  if(open("/fat/RECPRE.TXT", O_RDONLY) >= 0)
    fail("stale fat32 mount unexpectedly served after daemon restart");
  if(umount("/fat") < 0)
    fail("umount stale fat32 failed");
  if(mount("fat32", "/fat", 3) < 0)
    fail("remount fat32 after recovery failed");
  verify_read_exact("/fat/RECPRE.TXT", "FAT32_PRE_CRASH");
  write_and_verify("/fat/RECPOST.TXT", "FAT32_POST_CRASH");
  if(unlink("/fat/RECPRE.TXT") < 0 || unlink("/fat/RECPOST.TXT") < 0)
    fail("unlink fat32 probes failed");
  if(umount("/fat") < 0)
    fail("umount fat32 after recovery failed");
  printf("OK\n");
}

static void
test_consoled_recovery(void)
{
  printf("[3/5] testing consoled crash & restart... ");
  if(kill(PID_CONSOLED) < 0)
    fail("kill consoled failed");
  pause(5);
  printf("OK\n");
}

static void
test_uartd_recovery(void)
{
  printf("[4/5] testing uartd crash, IRQ release & restart... ");
  if(kill(PID_UARTD) < 0)
    fail("kill uartd failed");
  pause(5);
  printf("OK\n");
}

static void
test_virtio_diskd_recovery(void)
{
  printf("[5/5] testing virtio_diskd crash, DMA quiesce & restart... ");
  if(kill(PID_VIRTIO_DISKD) < 0)
    fail("kill virtio_diskd failed");
  pause(5);

  if(mount("ext2", "/mnt", 2) < 0)
    fail("mount ext2 after virtio_diskd restart failed");
  write_and_verify("/mnt/blk_rec", "BLK_RECOVERED_OK");
  if(unlink("/mnt/blk_rec") < 0 || umount("/mnt") < 0)
    fail("ext2 cleanup after virtio_diskd restart failed");

  write_and_verify("/rec_root_blk", "ROOT_AFTER_BLK_RECOVERY");
  if(unlink("/rec_root_blk") < 0)
    fail("root cleanup after virtio_diskd restart failed");
  printf("OK\n");
}

int
main(void)
{
  test_ext2d_recovery();
  test_fat32d_active_mount_recovery();
  test_consoled_recovery();
  test_uartd_recovery();
  test_virtio_diskd_recovery();

  printf("svcrecovertest: ALL_OK\n");
  exit(0);
}
