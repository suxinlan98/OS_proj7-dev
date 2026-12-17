// SPDX-License-Identifier: BSD-2-Clause
//
// End-to-end consistency check & self-healing verification for ext2d and fat32d:
//   1. Clean volumes pass fsck with 0 repairs; active mounts reject fsck.
//   2. Crashing ext2d while an open-but-unlinked multi-block file (direct +
//      indirect blocks) is pinned leaves real on-disk orphan dinodes and leaked
//      block bitmap bits; explicit fsck("ext2", 2) detects and reclaims them.
//   3. Dirty-bit automatic mount-time fsck on ext2 repairs crash leaks without
//      requiring manual fsck before mount.
//   4. Crashing fat32d while an open-but-unlinked multi-cluster file is pinned
//      leaves real on-disk leaked FAT cluster chains; explicit fsck("fat32", 3)
//      reclaims them across FAT0 and FAT1 while keeping live LFN/8.3 files intact.
//   5. Dirty-bit automatic mount-time fsck on FAT32 repairs crash leaks
//      transparently on remount.
//

#include "kernel/types.h"
#include "include/stat.h"
#include "include/fcntl.h"
#include "user/user.h"

static void
fail(const char *msg)
{
  printf("fscktest: FAIL: %s\n", msg);
  exit(1);
}

static int
must_findpid(const char *name)
{
  int pid = findpid(name);
  if(pid <= 0)
    fail("findpid failed");
  return pid;
}

static void
wait_restart(const char *name, int old_pid)
{
  for(int i = 0; i < 100; i++){
    int pid = findpid(name);
    if(pid > 0 && pid != old_pid)
      return;
    pause(1);
  }
  fail("daemon did not restart");
}

static void
write_pattern(int fd, char seed, int nbytes)
{
  char buf[512];
  int off = 0;
  while(off < nbytes){
    int chunk = nbytes - off;
    if(chunk > (int)sizeof(buf))
      chunk = sizeof(buf);
    for(int i = 0; i < chunk; i++)
      buf[i] = (char)(seed + ((off + i) % 23));
    if(write(fd, buf, chunk) != chunk)
      fail("write_pattern failed");
    off += chunk;
  }
}

static void
verify_file_text(const char *path, const char *expected)
{
  char buf[128];
  memset(buf, 0, sizeof(buf));
  int fd = open(path, O_RDONLY);
  if(fd < 0)
    fail("verify_file_text open failed");
  int r = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  int elen = strlen(expected);
  if(r != elen || strcmp(buf, expected) != 0)
    fail("verify_file_text content mismatch");
}

static void
test_clean_and_mounted_guards(void)
{
  printf("[1/5] testing clean fsck == 0 and active-mount guard... ");
  if(fsck("xv6", 1) >= 0 || fsck("ext2", 3) >= 0 || fsck("fat32", 2) >= 0)
    fail("invalid fstype/dev accepted by fsck");

  int r_ext2 = fsck("ext2", 2);
  if(r_ext2 != 0)
    fail("clean ext2 volume reported unexpected repairs");
  int r_fat = fsck("fat32", 3);
  if(r_fat != 0)
    fail("clean fat32 volume reported unexpected repairs");

  mkdir("/mnt");
  mkdir("/fat");
  if(mount("ext2", "/mnt", 2) < 0 || mount("fat32", "/fat", 3) < 0)
    fail("mount ext2/fat32 failed");
  if(fsck("ext2", 2) >= 0 || fsck("fat32", 3) >= 0)
    fail("fsck unexpectedly succeeded on mounted volume");
  if(umount("/mnt") < 0 || umount("/fat") < 0)
    fail("umount ext2/fat32 failed");

  if(fsck("ext2", 2) != 0 || fsck("fat32", 3) != 0)
    fail("cleanly unmounted volume reported unexpected repairs");
  printf("OK\n");
}

static void
test_ext2_explicit_fsck_after_crash(void)
{
  printf("[2/5] testing ext2 explicit fsck after open-unlinked daemon crash... ");
  if(mount("ext2", "/mnt", 2) < 0)
    fail("mount ext2 failed");

  int keep = open("/mnt/survivor.txt", O_CREATE | O_WRONLY | O_TRUNC);
  if(keep < 0 || write(keep, "EXT2_SURVIVOR_91", 16) != 16)
    fail("create ext2 survivor failed");
  close(keep);

  // Allocate 16 KiB (12 direct + 1 indirect table + 4 indirect data = 17 blocks)
  // and unlink while open so dinode + 17 blocks remain allocated on disk.
  int orph = open("/mnt/orphan.bin", O_CREATE | O_RDWR | O_TRUNC);
  if(orph < 0)
    fail("open ext2 orphan failed");
  write_pattern(orph, 'A', 16 * 1024);
  if(unlink("/mnt/orphan.bin") < 0)
    fail("unlink ext2 orphan while open failed");

  int old_pid = must_findpid("ext2d");
  kill(old_pid);
  wait_restart("ext2d", old_pid);
  close(orph);
  if(umount("/mnt") < 0)
    fail("umount stale /mnt failed");

  int rep1 = fsck("ext2", 2);
  if(rep1 < 18)
    fail("ext2 fsck did not reclaim orphan dinode + 17 leaked blocks");
  int rep2 = fsck("ext2", 2);
  if(rep2 != 0)
    fail("second ext2 fsck was not clean (0 repairs)");

  if(mount("ext2", "/mnt", 2) < 0)
    fail("remount ext2 after fsck failed");
  verify_file_text("/mnt/survivor.txt", "EXT2_SURVIVOR_91");
  if(unlink("/mnt/survivor.txt") < 0 || umount("/mnt") < 0)
    fail("cleanup ext2 survivor failed");
  printf("OK (repaired=%d)\n", rep1);
}

static void
test_ext2_auto_mount_fsck(void)
{
  printf("[3/5] testing ext2 dirty-bit automatic mount-time fsck... ");
  if(mount("ext2", "/mnt", 2) < 0)
    fail("mount ext2 failed");

  int orph = open("/mnt/auto_orph.bin", O_CREATE | O_RDWR | O_TRUNC);
  if(orph < 0)
    fail("open ext2 auto_orph failed");
  write_pattern(orph, 'K', 6 * 1024);
  if(unlink("/mnt/auto_orph.bin") < 0)
    fail("unlink ext2 auto_orph failed");

  int old_pid = must_findpid("ext2d");
  kill(old_pid);
  wait_restart("ext2d", old_pid);
  close(orph);
  if(umount("/mnt") < 0)
    fail("umount stale /mnt failed");

  // Directly mount without manual fsck: dirty s_state must trigger auto-repair.
  if(mount("ext2", "/mnt", 2) < 0)
    fail("auto-fsck mount ext2 failed");
  if(umount("/mnt") < 0)
    fail("umount ext2 after auto-fsck failed");
  if(fsck("ext2", 2) != 0)
    fail("ext2 auto-fsck on dirty mount left residual inconsistencies");
  printf("OK\n");
}

static void
test_fat32_explicit_fsck_after_crash(void)
{
  printf("[4/5] testing fat32 explicit fsck after open-unlinked daemon crash... ");
  if(mount("fat32", "/fat", 3) < 0)
    fail("mount fat32 failed");

  int keep = open("/fat/KEEP.TXT", O_CREATE | O_WRONLY | O_TRUNC);
  if(keep < 0 || write(keep, "FAT32_SURVIVOR_73", 17) != 17)
    fail("create fat32 survivor failed");
  close(keep);

  // Allocate 8 clusters (4 KiB at 512B/cluster) and unlink while open.
  int orph = open("/fat/ORPHAN.BIN", O_CREATE | O_RDWR | O_TRUNC);
  if(orph < 0)
    fail("open fat32 orphan failed");
  write_pattern(orph, 'M', 4096);
  if(unlink("/fat/ORPHAN.BIN") < 0)
    fail("unlink fat32 orphan while open failed");

  int old_pid = must_findpid("fat32d");
  kill(old_pid);
  wait_restart("fat32d", old_pid);
  close(orph);
  if(umount("/fat") < 0)
    fail("umount stale /fat failed");

  int rep1 = fsck("fat32", 3);
  if(rep1 < 8)
    fail("fat32 fsck did not reclaim 8 leaked FAT clusters");
  int rep2 = fsck("fat32", 3);
  if(rep2 != 0)
    fail("second fat32 fsck was not clean (0 repairs)");

  if(mount("fat32", "/fat", 3) < 0)
    fail("remount fat32 after fsck failed");
  verify_file_text("/fat/KEEP.TXT", "FAT32_SURVIVOR_73");
  verify_file_text("/fat/longfilename.txt", "fat32-lfn-ok\n");
  if(unlink("/fat/KEEP.TXT") < 0 || umount("/fat") < 0)
    fail("cleanup fat32 survivor failed");
  printf("OK (repaired=%d)\n", rep1);
}

static void
test_fat32_auto_mount_fsck(void)
{
  printf("[5/5] testing fat32 dirty-bit automatic mount-time fsck... ");
  if(mount("fat32", "/fat", 3) < 0)
    fail("mount fat32 failed");

  int orph = open("/fat/AUTOORPH.BIN", O_CREATE | O_RDWR | O_TRUNC);
  if(orph < 0)
    fail("open fat32 AUTOORPH failed");
  write_pattern(orph, 'Z', 3072);
  if(unlink("/fat/AUTOORPH.BIN") < 0)
    fail("unlink fat32 AUTOORPH failed");

  int old_pid = must_findpid("fat32d");
  kill(old_pid);
  wait_restart("fat32d", old_pid);
  close(orph);
  if(umount("/fat") < 0)
    fail("umount stale /fat failed");

  // Directly mount without manual fsck: dirty FAT[1] bit must trigger auto-repair.
  if(mount("fat32", "/fat", 3) < 0)
    fail("auto-fsck mount fat32 failed");
  if(umount("/fat") < 0)
    fail("umount fat32 after auto-fsck failed");
  if(fsck("fat32", 3) != 0)
    fail("fat32 auto-fsck on dirty mount left residual inconsistencies");
  printf("OK\n");
}

int
main(void)
{
  printf("=== fscktest: start ===\n");
  test_clean_and_mounted_guards();
  test_ext2_explicit_fsck_after_crash();
  test_ext2_auto_mount_fsck();
  test_fat32_explicit_fsck_after_crash();
  test_fat32_auto_mount_fsck();
  printf("fscktest: ALL_OK [TOKEN:FSCK_SELF_HEAL_OK_6204]\n");
  exit(0);
}
