// SPDX-License-Identifier: BSD-2-Clause
//
// Idempotent fault-injection and service crash-recovery verification suite.
// Discovers live service PIDs dynamically via findsrvpid() (no hardcoded PIDs),
// verifies that killing resident services (ext2d, fat32d, consoled, uartd,
// virtio_diskd, xv6fsd, timerd) never crashes the kernel, vfsd, or unrelated
// services, confirms init restarts each crashed service with a new PID, and
// asserts a completely clean post-recovery mount/dcache/FD state at completion.
//

#include "kernel/include/types.h"
#include "kernel/include/param.h"
#include "kernel/include/ipc.h"
#include "include/stat.h"
#include "include/fcntl.h"
#include "include/fs_param.h"
#include "abi/timer_abi.h"
#include "user/lib/user.h"

_Static_assert(NVNODE == 3 * NINODE,
               "svcrecovertest saturation assumes NVNODE == 3 * NINODE");
_Static_assert(NDENTRY == NVNODE,
               "svcrecovertest saturation assumes NDENTRY == NVNODE");

// ---- Path, Readiness & Stale-FD Helpers ----

static void
fail(const char *msg)
{
  printf("svcrecovertest: FAIL: %s\n", msg);
  exit(1);
}

static void
append_component(char *path, const char *comp)
{
  uint len = strlen(path);
  uint clen = strlen(comp);
  if(len + 1 + clen + 1 > MAXPATH)
    fail("path buffer overflow while building test path");
  path[len] = '/';
  memmove(path + len + 1, comp, clen + 1);
}

static void
append_rel_component(char *path, const char *comp)
{
  uint len = strlen(path);
  uint clen = strlen(comp);
  uint need = len + (len > 0 ? 1 : 0) + clen + 1;
  if(need > MAXPATH)
    fail("relative path buffer overflow while building test path");
  if(len > 0)
    path[len++] = '/';
  memmove(path + len, comp, clen + 1);
}

static void
strip_last_component(char *path)
{
  uint len = strlen(path);
  if(len == 0)
    fail("cannot strip empty path");
  uint cut = len;
  while(cut > 0 && path[cut - 1] != '/')
    cut--;
  if(cut == 0){
    path[0] = '\0';
    return;
  }
  if(cut == 1)
    path[0] = '\0';
  else
    path[cut - 1] = '\0';
}

static int
path_opens(const char *path)
{
  int fd = open(path, O_RDONLY);
  if(fd < 0)
    return 0;
  close(fd);
  return 1;
}

static void
wait_path_ready(const char *path, const char *msg)
{
  for(int i = 0; i < 100; i++){
    if(path_opens(path))
      return;
    pause(1);
  }
  fail(msg);
}

static void
verify_stale_file_fd(int fd, const char *msg)
{
  char buf[16];
  struct stat st;
  if(read(fd, buf, sizeof(buf)) >= 0)
    fail(msg);
  if(write(fd, "X", 1) >= 0)
    fail(msg);
  if(fstat(fd, &st) >= 0)
    fail(msg);
  if(close(fd) < 0)
    fail("closing invalidated file FD failed");
}

static void
verify_stale_dir_fd(int fd, const char *msg)
{
  uchar dbuf[64];
  struct stat st;
  if(getdents(fd, dbuf, sizeof(dbuf)) >= 0)
    fail(msg);
  if(fstat(fd, &st) >= 0)
    fail(msg);
  if(close(fd) < 0)
    fail("closing invalidated directory FD failed");
}

static int
must_findsrvpid(const char *name)
{
  int pid = findsrvpid(name);
  if(pid <= 0)
    fail("findpid failed");
  return pid;
}

static int
wait_restart(const char *name, int old_pid)
{
  for(int i = 0; i < 100; i++){
    int pid = findsrvpid(name);
    if(pid > 0 && pid != old_pid)
      return pid;
    pause(1);
  }
  fail("service did not restart with a new pid");
  return -1;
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
cleanup_startup_probes(void)
{
  umount("/mnt/a/b/sub");
  umount("/mnt/sub");
  umount("/mnt");
  umount("/fat");
  unlink("/mnt/a/b/sub");
  unlink("/mnt/a/b");
  unlink("/mnt/a");
  unlink("/mnt/sub");
  unlink("/mnt");
  unlink("/fat");
  unlink("/rec_root_check");
  unlink("/rec_root_up");
  unlink("/rec_blk_root");
  unlink("/rec_xv6_pre");
  unlink("/rec_xv6_post");
  unlink("/rec_xv6_orphan");
  unlink("/rec_xv6_sub");
  unlink("/av_root");
  unlink("/av_root2");
}

// ---- Single-Service Crash & Auto-Recovery Tests ----

static int
test_ext2d_recovery(void)
{
  printf("[1/9] testing ext2d auto-recovery, stale FD invalidation & nested mount... ");
  if(mkdir("/mnt") < 0)
    fail("mkdir /mnt for ext2d test failed");
  if(mount("ext2", "/mnt", 2) < 0)
    fail("initial mount ext2 failed");
  write_and_verify("/mnt/rec_pre", "EXT2_PRE_CRASH_OK");
  if(mkdir("/mnt/a") < 0 || mkdir("/mnt/a/b") < 0 || mkdir("/mnt/a/b/sub") < 0)
    fail("mkdir nested /mnt/a/b/sub failed");
  if(mount("fat32", "/mnt/a/b/sub", 3) < 0)
    fail("nested mount fat32 on /mnt/a/b/sub failed");

  int stale_file_fd = open("/mnt/rec_pre", O_RDWR);
  if(stale_file_fd < 0)
    fail("open pre-crash ext2 file FD failed");
  char lead[4];
  if(read(stale_file_fd, lead, sizeof(lead)) != (int)sizeof(lead))
    fail("pre-crash ext2 file read failed");
  int stale_dir_fd = open("/mnt", O_RDONLY);
  if(stale_dir_fd < 0)
    fail("open pre-crash ext2 directory FD failed");
  uchar dbuf[64];
  if(getdents(stale_dir_fd, dbuf, sizeof(dbuf)) <= 0)
    fail("pre-crash ext2 getdents failed");

  // Park a child process with cwd standing directly on submount root /mnt
  // across the ext2d crash so recovery must migrate its cwd to new_root.
  int p2c[2], c2p[2];
  if(pipe(p2c) < 0 || pipe(c2p) < 0)
    fail("pipe for ext2 submount cwd child failed");
  int cwd_pid = fork();
  if(cwd_pid < 0)
    fail("fork ext2 submount cwd child failed");
  if(cwd_pid == 0){
    close(p2c[1]);
    close(c2p[0]);
    close(stale_file_fd);
    close(stale_dir_fd);
    if(chdir("/mnt") < 0)
      exit(10);
    char ch = 'R';
    if(write(c2p[1], &ch, 1) != 1)
      exit(11);
    if(read(p2c[0], &ch, 1) != 1)
      exit(12);
    // Relative lookups from submount root cwd must succeed without re-calling chdir.
    int rfd = open("rec_pre", O_RDONLY);
    if(rfd < 0)
      exit(13);
    char rbuf[32];
    memset(rbuf, 0, sizeof(rbuf));
    if(read(rfd, rbuf, sizeof(rbuf) - 1) != 17 ||
       memcmp(rbuf, "EXT2_PRE_CRASH_OK", 17) != 0)
      exit(14);
    close(rfd);
    int dot_fd = open(".", O_RDONLY);
    if(dot_fd < 0 || getdents(dot_fd, dbuf, sizeof(dbuf)) <= 0)
      exit(15);
    close(dot_fd);
    int up_fd = open("../README", O_RDONLY);
    if(up_fd < 0)
      exit(16);
    close(up_fd);
    ch = 'K';
    if(write(c2p[1], &ch, 1) != 1)
      exit(17);
    close(p2c[0]);
    close(c2p[1]);
    exit(0);
  }
  close(p2c[0]);
  close(c2p[1]);
  char sync = 0;
  if(read(c2p[0], &sync, 1) != 1 || sync != 'R')
    fail("ext2 submount cwd child did not reach barrier");

  int old_pid = must_findsrvpid("ext2d");
  if(kill(old_pid) < 0)
    fail("kill ext2d failed");

  // Unrelated root filesystem (xv6fsd) stays healthy during ext2d crash.
  write_and_verify("/rec_root_check", "ROOT_HEALTHY_1");
  if(unlink("/rec_root_check") < 0)
    fail("unlink root check failed");

  int new_pid = wait_restart("ext2d", old_pid);
  wait_path_ready("/mnt/rec_pre", "ext2 mount was not automatically recovered");

  sync = 'G';
  if(write(p2c[1], &sync, 1) != 1)
    fail("wake ext2 submount cwd child failed");
  if(read(c2p[0], &sync, 1) != 1 || sync != 'K')
    fail("ext2 submount cwd child migration check failed");
  close(p2c[1]);
  close(c2p[0]);
  int cwst = -1;
  if(wait(&cwst) != cwd_pid || cwst != 0)
    fail("ext2 submount cwd child exited with error");

  // Old FDs stay invalidated across the recovery mount generation change.
  verify_stale_file_fd(stale_file_fd, "stale ext2 file FD resurrected after recovery");
  verify_stale_dir_fd(stale_dir_fd, "stale ext2 directory FD resurrected after recovery");

  // New path access succeeds with pre-crash contents, and a fresh open starts
  // at offset 0 rather than inheriting the stale FD's business state.
  verify_read_exact("/mnt/rec_pre", "EXT2_PRE_CRASH_OK");
  int fresh_fd = open("/mnt/rec_pre", O_RDWR);
  if(fresh_fd < 0)
    fail("fresh open of auto-recovered ext2 file failed");
  char fresh_buf[32];
  memset(fresh_buf, 0, sizeof(fresh_buf));
  int fresh_n = read(fresh_fd, fresh_buf, sizeof(fresh_buf) - 1);
  if(fresh_n != 17 || memcmp(fresh_buf, "EXT2_PRE_CRASH_OK", 17) != 0)
    fail("fresh ext2 FD inherited stale offset or session state");
  close(fresh_fd);
  int ad = open("/mnt/a", O_RDONLY);
  if(ad < 0)
    fail("recovered ext2 skeleton dir /mnt/a not accessible");
  close(ad);

  // Deep nested child mount /mnt/a/b/sub (fat32d) remains reachable across the
  // migrated dcache skeleton, including cross-mount ".." back out to "/".
  write_and_verify("/mnt/a/b/sub/NESTED.TXT", "FAT32_CHILD_REACHABLE");
  write_and_verify("/rec_root_up", "ROOT_VIA_SKELETON_OK");
  verify_read_exact("/mnt/a/b/sub/../../../../rec_root_up",
                    "ROOT_VIA_SKELETON_OK");
  if(unlink("/rec_root_up") < 0)
    fail("unlink /rec_root_up failed");
  if(unlink("/mnt/a/b/sub/NESTED.TXT") < 0)
    fail("unlink nested /mnt/a/b/sub probe failed");

  // Parent /mnt cannot unmount while child /mnt/a/b/sub is still mounted, yet
  // bottom-up /mnt/a/b/sub -> /mnt unmount succeeds cleanly without deadlock.
  if(umount("/mnt") >= 0)
    fail("parent /mnt unmounted while nested /mnt/a/b/sub still mounted");
  if(umount("/mnt/a/b/sub") < 0)
    fail("nested /mnt/a/b/sub unmount deadlocked after parent ext2d recovery");
  if(umount("/mnt") < 0)
    fail("stale /mnt unmount after /mnt/a/b/sub unmount failed");

  // Explicit mount/umount semantics remain intact after automatic recovery.
  if(mount("ext2", "/mnt", 2) < 0)
    fail("explicit remount ext2 after auto-recovery failed");
  verify_read_exact("/mnt/rec_pre", "EXT2_PRE_CRASH_OK");
  write_and_verify("/mnt/rec_post", "EXT2_POST_CRASH_OK");
  if(unlink("/mnt/rec_pre") < 0 || unlink("/mnt/rec_post") < 0 ||
     unlink("/mnt/a/b/sub") < 0 || unlink("/mnt/a/b") < 0 ||
     unlink("/mnt/a") < 0)
    fail("unlink ext2 probes failed");
  if(umount("/mnt") < 0)
    fail("umount ext2 after recovery failed");
  if(unlink("/mnt") < 0)
    fail("unlink /mnt after ext2 recovery failed");
  printf("OK\n");
  return new_pid;
}

static int
test_fat32d_active_mount_recovery(void)
{
  printf("[2/9] testing fat32d auto-recovery & stale FD invalidation... ");
  if(mkdir("/fat") < 0 || mkdir("/mnt") < 0)
    fail("mkdir /fat or /mnt for fat32d test failed");
  if(mount("fat32", "/fat", 3) < 0)
    fail("initial mount fat32 failed");
  write_and_verify("/fat/RECPRE.TXT", "FAT32_PRE_CRASH");

  int stale_file_fd = open("/fat/RECPRE.TXT", O_RDWR);
  if(stale_file_fd < 0)
    fail("open pre-crash fat32 file FD failed");
  char lead[4];
  if(read(stale_file_fd, lead, sizeof(lead)) != (int)sizeof(lead))
    fail("pre-crash fat32 file read failed");
  int stale_dir_fd = open("/fat", O_RDONLY);
  if(stale_dir_fd < 0)
    fail("open pre-crash fat32 directory FD failed");
  uchar dbuf[64];
  if(getdents(stale_dir_fd, dbuf, sizeof(dbuf)) <= 0)
    fail("pre-crash fat32 getdents failed");

  // Crash fat32d while /fat is actively mounted.
  int old_pid = must_findsrvpid("fat32d");
  if(kill(old_pid) < 0)
    fail("kill fat32d failed");

  int new_pid = wait_restart("fat32d", old_pid);

  // Unrelated ext2d and xv6fsd remain fully operational during fat32d recovery.
  if(mount("ext2", "/mnt", 2) < 0)
    fail("ext2 mount while fat32 crashed failed");
  write_and_verify("/mnt/iso_ok", "ISOLATION_OK");
  if(unlink("/mnt/iso_ok") < 0 || umount("/mnt") < 0 || unlink("/mnt") < 0)
    fail("ext2 cleanup failed");

  wait_path_ready("/fat/RECPRE.TXT", "fat32 mount was not automatically recovered");
  verify_stale_file_fd(stale_file_fd, "stale fat32 file FD resurrected after recovery");
  verify_stale_dir_fd(stale_dir_fd, "stale fat32 directory FD resurrected after recovery");
  verify_read_exact("/fat/RECPRE.TXT", "FAT32_PRE_CRASH");
  int fresh_fd = open("/fat/RECPRE.TXT", O_RDWR);
  if(fresh_fd < 0)
    fail("fresh open of auto-recovered fat32 file failed");
  char fresh_buf[32];
  memset(fresh_buf, 0, sizeof(fresh_buf));
  int fresh_n = read(fresh_fd, fresh_buf, sizeof(fresh_buf) - 1);
  if(fresh_n != 15 || memcmp(fresh_buf, "FAT32_PRE_CRASH", 15) != 0)
    fail("fresh fat32 FD inherited stale offset or session state");
  close(fresh_fd);

  write_and_verify("/fat/RECPOST.TXT", "FAT32_POST_CRASH");
  if(unlink("/fat/RECPOST.TXT") < 0)
    fail("unlink fat32 post-recovery probe failed");

  // Explicit unmount + remount still preserves the recovered volume contents.
  if(umount("/fat") < 0)
    fail("explicit umount of auto-recovered fat32 failed");
  if(mount("fat32", "/fat", 3) < 0)
    fail("explicit remount fat32 after auto-recovery failed");
  verify_read_exact("/fat/RECPRE.TXT", "FAT32_PRE_CRASH");
  if(unlink("/fat/RECPRE.TXT") < 0)
    fail("unlink fat32 pre-crash probe failed");
  if(umount("/fat") < 0)
    fail("umount fat32 after recovery failed");
  if(unlink("/fat") < 0)
    fail("unlink /fat after fat32 recovery failed");
  printf("OK\n");
  return new_pid;
}

static int
test_consoled_recovery(void)
{
  printf("[3/9] testing consoled crash, blocked read(0) fail & restart... ");

  int rdy[2], res[2];
  if(pipe(rdy) < 0 || pipe(res) < 0)
    fail("consoled test pipe failed");

  int reader = fork();
  if(reader < 0)
    fail("consoled test fork failed");
  if(reader == 0){
    close(rdy[0]);
    close(res[0]);
    char tag = 'C';
    if(write(rdy[1], &tag, 1) != 1)
      exit(10);
    close(rdy[1]);
    char c = 0;
    int rr = read(0, &c, 1);
    if(write(res[1], &rr, sizeof(rr)) != (int)sizeof(rr))
      exit(11);
    close(res[1]);
    exit((rr == -1) ? 0 : 12);
  }
  close(rdy[1]);
  close(res[1]);
  char sync = 0;
  if(read(rdy[0], &sync, 1) != 1 || sync != 'C')
    fail("consoled reader child did not reach barrier");
  close(rdy[0]);
  pause(2);

  int old_pid = must_findsrvpid("consoled");
  if(kill(old_pid) < 0)
    fail("kill consoled failed");

  int child_rr = 0;
  if(read(res[0], &child_rr, sizeof(child_rr)) != (int)sizeof(child_rr) ||
     child_rr != -1)
    fail("blocked read(0) did not return -1 on consoled crash");
  close(res[0]);

  int rst = -1;
  if(wait(&rst) != reader || rst != 0)
    fail("consoled reader child did not exit cleanly after read(0) == -1");

  int new_pid = wait_restart("consoled", old_pid);
  struct stat st;
  if(fstat(0, &st) < 0 || st.type != T_DEVICE)
    fail("fstat(0) failed after consoled restart");
  if(write(1, "OK\n", 3) != 3)
    fail("console write failed after consoled restart");
  return new_pid;
}

// Unlike consoled death, uartd restart must keep the blocked read(0) waiter alive.
static int
test_uartd_recovery(void)
{
  printf("[4/9] testing uartd crash, IRQ release, blocked read(0) survival & restart... ");

  int rdy[2];
  if(pipe(rdy) < 0)
    fail("uartd test pipe failed");

  int reader = fork();
  if(reader < 0)
    fail("uartd test fork failed");
  if(reader == 0){
    close(rdy[0]);
    char tag = 'U';
    if(write(rdy[1], &tag, 1) != 1)
      exit(10);
    close(rdy[1]);
    char c = 0;
    int rr = read(0, &c, 1);
    exit((rr == -1) ? 21 : 22);
  }
  close(rdy[1]);
  char sync = 0;
  if(read(rdy[0], &sync, 1) != 1 || sync != 'U')
    fail("uartd reader child did not reach barrier");
  close(rdy[0]);
  pause(2);

  int old_pid = must_findsrvpid("uartd");
  if(kill(old_pid) < 0)
    fail("kill uartd failed");
  int new_pid = wait_restart("uartd", old_pid);
  pause(2);

  int wst = -1;
  if(wait_nohang(&wst) != 0)
    fail("blocked read(0) spuriously exited across uartd crash & restart");

  if(kill(reader) < 0)
    fail("kill uartd test reader failed");
  if(wait(&wst) != reader)
    fail("wait killed uartd test reader failed");

  struct stat st;
  if(fstat(0, &st) < 0 || st.type != T_DEVICE)
    fail("fstat(0) failed after uartd restart");
  if(write(1, "OK\n", 3) != 3)
    fail("console write failed after uartd restart");
  return new_pid;
}

static int
test_virtio_diskd_recovery(void)
{
  printf("[5/9] testing virtio_diskd crash, DMA quiesce & restart... ");
  if(mkdir("/mnt") < 0)
    fail("mkdir /mnt for virtio_diskd test failed");
  int old_pid = must_findsrvpid("virtio_diskd");
  if(kill(old_pid) < 0)
    fail("kill virtio_diskd failed");
  int new_pid = wait_restart("virtio_diskd", old_pid);

  if(mount("ext2", "/mnt", 2) < 0)
    fail("mount ext2 after virtio_diskd restart failed");
  write_and_verify("/mnt/blk_rec", "BLK_RECOVERED_OK");
  if(unlink("/mnt/blk_rec") < 0 || umount("/mnt") < 0 || unlink("/mnt") < 0)
    fail("cleanup ext2 after virtio_diskd restart failed");

  write_and_verify("/rec_blk_root", "ROOT_BLK_RECOVERED_OK");
  if(unlink("/rec_blk_root") < 0)
    fail("cleanup root after virtio_diskd restart failed");
  printf("OK\n");
  return new_pid;
}

static int
test_xv6fsd_recovery(void)
{
  printf("[6/9] testing xv6fsd crash, root auto-remount, stale-FD invalidation & orphan reclaim... ");

  if(mkdir("/mnt") < 0 || mkdir("/mnt/sub") < 0)
    fail("mkdir /mnt/sub for xv6fsd test failed");
  unlink("/rec_xv6_pre");
  unlink("/rec_xv6_post");
  unlink("/rec_xv6_orphan");
  unlink("/rec_xv6_sub");

  write_and_verify("/rec_xv6_pre", "XV6_PRE_CRASH_OK");
  if(mkdir("/rec_xv6_sub") < 0)
    fail("mkdir /rec_xv6_sub failed");

  int stale_fd = open("/rec_xv6_pre", O_RDWR);
  if(stale_fd < 0)
    fail("open stale_fd failed");

  // Pre-crash root directory FDs (both at off == 0 and mid-stream off > 0)
  // must fail honestly across crash without silent FD resurrection.
  int idle_root_fd = open("/", O_RDONLY);
  if(idle_root_fd < 0)
    fail("open idle_root_fd failed");
  int half_root_fd = open("/", O_RDONLY);
  uchar dbuf[32];
  if(half_root_fd < 0 || getdents(half_root_fd, dbuf, sizeof(dbuf)) <= 0)
    fail("open/partial-getdents half_root_fd failed");

  // Open-unlinked file on "/" whose disk inode is pinned solely in xv6fsd RAM.
  int orphan_fd = open("/rec_xv6_orphan", O_CREATE | O_RDWR | O_TRUNC);
  if(orphan_fd < 0)
    fail("open /rec_xv6_orphan failed");
  if(write(orphan_fd, "XV6_ORPHAN_DATA", 15) != 15)
    fail("write /rec_xv6_orphan failed");
  struct stat ost;
  if(fstat(orphan_fd, &ost) < 0 || ost.ino == 0)
    fail("fstat /rec_xv6_orphan failed");
  if(unlink("/rec_xv6_orphan") < 0)
    fail("unlink /rec_xv6_orphan while open failed");

  // Park a child with cwd in a non-root subdirectory (/rec_xv6_sub) across crash.
  int p2c[2], c2p[2];
  if(pipe(p2c) < 0 || pipe(c2p) < 0)
    fail("pipe for subdir cwd child failed");
  int sub_pid = fork();
  if(sub_pid < 0)
    fail("fork subdir cwd child failed");
  if(sub_pid == 0){
    close(p2c[1]);
    close(c2p[0]);
    close(stale_fd);
    close(idle_root_fd);
    close(half_root_fd);
    close(orphan_fd);
    if(chdir("/rec_xv6_sub") < 0)
      exit(10);
    char ch = 'R';
    if(write(c2p[1], &ch, 1) != 1)
      exit(11);
    if(read(p2c[0], &ch, 1) != 1)
      exit(12);
    // Stale non-root cwd must reject relative lookups after xv6fsd restart.
    if(open("probe", O_CREATE | O_RDWR) >= 0)
      exit(13);
    if(open(".", O_RDONLY) >= 0)
      exit(14);
    // Explicit chdir("/") heals the process working directory.
    if(chdir("/") < 0)
      exit(15);
    int rfd = open("README", O_RDONLY);
    if(rfd < 0)
      exit(16);
    close(rfd);
    ch = 'K';
    if(write(c2p[1], &ch, 1) != 1)
      exit(17);
    close(p2c[0]);
    close(c2p[1]);
    exit(0);
  }
  close(p2c[0]);
  close(c2p[1]);
  char sync = 0;
  if(read(c2p[0], &sync, 1) != 1 || sync != 'R')
    fail("subdir cwd child did not reach barrier");

  // Mount ext2 on multi-level /mnt/sub before crashing xv6fsd to verify
  // root skeleton migration across xv6fsd restart.
  if(mount("ext2", "/mnt/sub", 2) < 0)
    fail("mount ext2 before xv6fsd crash failed");
  int ext2_fd = open("/mnt/sub/ext2_during_xv6_crash", O_CREATE | O_RDWR | O_TRUNC);
  if(ext2_fd < 0)
    fail("open ext2 file before xv6fsd crash failed");

  int old_pid = must_findsrvpid("xv6fsd");
  if(kill(old_pid) < 0)
    fail("kill xv6fsd failed");

  // Open FD on ext2 continues working independently of xv6fsd.
  if(write(ext2_fd, "EXT2_ISOLATED_OK", 16) != 16)
    fail("ext2 write during xv6fsd crash failed");
  close(ext2_fd);

  int new_pid = wait_restart("xv6fsd", old_pid);

  // First touch after restart via pre-crash non-root FD must fail honestly (-1)
  // while triggering root auto-remount and WAL/orphan reclamation on xv6fsd.
  char sbuf[16];
  struct stat cst;
  if(read(stale_fd, sbuf, sizeof(sbuf)) >= 0)
    fail("pre-crash stale_fd read unexpectedly succeeded");
  if(write(stale_fd, "X", 1) >= 0 || fstat(stale_fd, &cst) >= 0)
    fail("pre-crash stale_fd write/fstat unexpectedly succeeded");
  if(read(orphan_fd, sbuf, sizeof(sbuf)) >= 0 ||
     write(orphan_fd, "X", 1) >= 0 ||
     fstat(orphan_fd, &cst) >= 0)
    fail("pre-crash orphan_fd I/O unexpectedly succeeded");
  if(getdents(idle_root_fd, dbuf, sizeof(dbuf)) >= 0 ||
     fstat(idle_root_fd, &cst) >= 0 ||
     close(idle_root_fd) < 0)
    fail("pre-crash idle root directory FD (off == 0) unexpectedly resurrected");
  if(getdents(half_root_fd, dbuf, sizeof(dbuf)) >= 0 ||
     fstat(half_root_fd, &cst) >= 0 ||
     close(half_root_fd) < 0)
    fail("pre-crash mid-stream root directory FD unexpectedly resurrected");

  // Console stdio fstat(0) must stay healthy across xv6fsd restart.
  if(fstat(0, &cst) < 0 || cst.type != T_DEVICE)
    fail("fstat(0) failed after xv6fsd restart");

  // Let subdir-cwd child verify stale relative path rejection and chdir("/") heal.
  sync = 'G';
  if(write(p2c[1], &sync, 1) != 1)
    fail("wake subdir cwd child failed");
  if(read(c2p[0], &sync, 1) != 1 || sync != 'K')
    fail("subdir cwd child check failed");
  close(p2c[1]);
  close(c2p[0]);
  int wstatus = -1;
  if(wait(&wstatus) != sub_pid || wstatus != 0)
    fail("subdir cwd child exited with error");

  // Root cwd ("/") of this process auto-migrated; relative & "/" reads succeed.
  int readme_fd = open("README", O_RDONLY);
  if(readme_fd < 0)
    fail("relative open from root cwd failed after xv6fsd restart");
  close(readme_fd);

  int root_dir_fd = open("/", O_RDONLY);
  if(root_dir_fd < 0 || fstat(root_dir_fd, &cst) < 0 ||
     cst.type != T_DIR || getdents(root_dir_fd, dbuf, sizeof(dbuf)) <= 0)
    fail("open/fstat/getdents on / failed after xv6fsd restart");
  close(root_dir_fd);

  if(open("/rec_xv6_orphan", O_RDONLY) >= 0)
    fail("unlinked orphan file reappeared after xv6fsd restart");
  verify_read_exact("/rec_xv6_pre", "XV6_PRE_CRASH_OK");

  // Allocate a new file while orphan_fd (holding ost.ino in old mount generation)
  // is still open: xv6_ireclaim() must have freed ost.ino for reuse, and neither
  // write(orphan_fd) nor close(orphan_fd) may corrupt or FS_OP_FORGET the new file.
  int post_fd = open("/rec_xv6_post", O_CREATE | O_RDWR | O_TRUNC);
  if(post_fd < 0)
    fail("create /rec_xv6_post failed");
  struct stat pst;
  if(fstat(post_fd, &pst) < 0)
    fail("fstat /rec_xv6_post failed");
  if(pst.ino != ost.ino)
    fail("open-unlinked xv6 inode was not reclaimed on root auto-remount");
  if(write(post_fd, "XV6_POST_ABA_SAFE", 17) != 17)
    fail("write /rec_xv6_post failed");

  if(write(orphan_fd, "CORRUPT!", 8) >= 0)
    fail("stale orphan_fd write succeeded after ino reuse");
  if(close(orphan_fd) < 0 || close(stale_fd) < 0)
    fail("closing invalidated pre-crash FDs failed");
  close(post_fd);

  verify_read_exact("/rec_xv6_post", "XV6_POST_ABA_SAFE");

  // Active nested child mount (/mnt/sub) and cross-mount ".." back to "/" remain intact.
  verify_read_exact("/mnt/sub/ext2_during_xv6_crash", "EXT2_ISOLATED_OK");
  verify_read_exact("/mnt/sub/../../rec_xv6_pre", "XV6_PRE_CRASH_OK");
  if(unlink("/mnt/sub/ext2_during_xv6_crash") < 0)
    fail("unlink ext2 probe after xv6fsd restart failed");
  if(umount("/mnt/sub") < 0)
    fail("umount /mnt/sub after xv6fsd restart failed");
  if(unlink("/mnt/sub") < 0 || unlink("/mnt") < 0)
    fail("unlink /mnt/sub or /mnt after xv6fsd restart failed");

  if(unlink("/rec_xv6_pre") < 0 ||
     unlink("/rec_xv6_post") < 0 ||
     unlink("/rec_xv6_sub") < 0)
    fail("cleanup xv6 probes failed");

  printf("OK\n");
  return new_pid;
}

static int
test_timerd_recovery(void)
{
  printf("[6b] testing timerd crash, in-flight sleeper wake & 0-tick restart... ");

  int tcap = timerd_cap();
  if(tcap < 0)
    fail("timerd_cap failed");

  int rdy[2];
  if(pipe(rdy) < 0)
    fail("timerd test pipe failed");

  int sleeper = fork();
  if(sleeper < 0)
    fail("timerd test fork failed");
  if(sleeper == 0){
    close(rdy[0]);
    char c = 'S';
    if(write(rdy[1], &c, 1) != 1)
      exit(10);
    close(rdy[1]);
    // Must fail fast with -1 (EIPC_DEAD) when timerd crashes mid-sleep.
    if(pause(200) != -1)
      exit(11);
    exit(0);
  }
  close(rdy[1]);
  char ch = 0;
  if(read(rdy[0], &ch, 1) != 1 || ch != 'S')
    fail("timerd sleeper did not reach barrier");
  close(rdy[0]);
  pause(1);

  int rep_raw = ipc_ep_create();
  int rep_r = (rep_raw >= 0) ? ipc_cap_mint(rep_raw, CAP_R, 0) : -1;
  if(rep_raw >= 0)
    ipc_close(rep_raw);
  if(rep_r < 0)
    fail("timerd async reply_cap create failed");

  struct ipc_request_msg areq;
  memset(&areq, 0, sizeof(areq));
  areq.tag = TIMER_OP_SLEEP;
  areq.data[0] = 200;
  if(ipc_acall(tcap, rep_r, 0x71E0ULL, &areq, 0, 0) != EIPC_OK)
    fail("timerd pre-crash ipc_acall failed");

  int old_pid = must_findsrvpid("timerd");
  if(kill(old_pid) < 0)
    fail("kill timerd failed");

  // Wait boundedly by hardware uptime() ticks while timerd restarts in 0 ticks.
  uint t0 = (uint)uptime();
  int new_pid = -1;
  while((uint)uptime() - t0 < 50U){
    int pid = findsrvpid("timerd");
    if(pid > 0 && pid != old_pid){
      new_pid = pid;
      break;
    }
    (void)pause(1);
  }
  if(new_pid <= 0)
    fail("timerd did not restart with a new pid");

  struct ipc_request_msg ev;
  struct ipc_async_done done;
  memset(&ev, 0, sizeof(ev));
  memset(&done, 0, sizeof(done));
  if(ipc_recv(rep_r, &ev) != EIPC_OK || ev.tag != IPC_TAG_ASYNC ||
     ipc_areap(rep_r, &done, 1) != 1 ||
     done.cookie != 0x71E0ULL || done.ipc_ret != EIPC_DEAD)
    fail("in-flight async TIMER_OP_SLEEP did not fail cleanly with EIPC_DEAD");
  ipc_close(rep_r);

  int sst = -1;
  if(wait(&sst) != sleeper || sst != 0)
    fail("in-flight sync pause(200) did not fail fast with -1 on timerd crash");

  // Inherited CAP_NAME_TIMERD works seamlessly against the restarted timerd.
  uint tp0 = (uint)uptime();
  if(pause(2) != 0 || (uint)uptime() - tp0 < 2U)
    fail("pause(2) failed after timerd recovery");

  printf("[6b] timerd recovery OK\n");
  return new_pid;
}

// ---- Staging Failure Rollback & Backoff Races ----

static int
test_recovery_failure_rollback(void)
{
  printf("[7/9] testing failed recovery keeps mount dead & rolls back cleanly... ");
  char xpath[MAXPATH];
  char epath[MAXPATH];
  char fchain[MAXPATH];
  memset(xpath, 0, sizeof(xpath));
  memset(epath, 0, sizeof(epath));
  memset(fchain, 0, sizeof(fchain));

  // Saturate all three backend caches and the VFS vnode/dentry tables with
  // pinned directory chains (95 dirs per filesystem: 1 root + 95 = NINODE=96,
  // total 288 = NVNODE = NDENTRY). Each chain leaf is pinned by a mountpoint
  // or by a child process cwd, so vfsd cannot allocate the replacement root
  // vnode/dentry during automatic recovery.
  for(int i = 0; i < 94; i++){
    append_component(xpath, "d");
    if(mkdir(xpath) < 0)
      fail("failure test: mkdir xv6 saturation chain failed");
  }
  append_component(xpath, "mnt");
  if(mkdir(xpath) < 0)
    fail("failure test: mkdir xv6 mountpoint failed");
  if(mount("ext2", xpath, 2) < 0)
    fail("failure test: mount ext2 on deep skeleton failed");

  strcpy(epath, xpath);
  for(int i = 0; i < 94; i++){
    append_component(epath, "d");
    if(mkdir(epath) < 0)
      fail("failure test: mkdir ext2 saturation chain failed");
  }
  append_component(epath, "fat");
  if(mkdir(epath) < 0)
    fail("failure test: mkdir ext2 mountpoint failed");
  if(mount("fat32", epath, 3) < 0)
    fail("failure test: mount fat32 on deep ext2 skeleton failed");

  if(chdir(epath) < 0)
    fail("failure test: chdir into nested fat32 root failed");
  for(int i = 0; i < 95; i++){
    append_rel_component(fchain, "d");
    if(mkdir(fchain) < 0)
      fail("failure test: mkdir fat32 saturation chain failed");
  }

  // Pin deepest fat32 dir via cwd so dcache eviction cannot reclaim saturation slots.
  int p2c[2], c2p[2];
  if(pipe(p2c) < 0 || pipe(c2p) < 0)
    fail("failure test: pipe for fat32 leaf pin failed");
  int pin_pid = fork();
  if(pin_pid < 0)
    fail("failure test: fork fat32 leaf pin child failed");
  if(pin_pid == 0){
    close(p2c[1]);
    close(c2p[0]);
    if(chdir(fchain) < 0)
      exit(20);
    char ch = 'R';
    if(write(c2p[1], &ch, 1) != 1)
      exit(21);
    if(read(p2c[0], &ch, 1) != 1)
      exit(22);
    exit(0);
  }
  close(p2c[0]);
  close(c2p[1]);
  char sync = 0;
  if(read(c2p[0], &sync, 1) != 1 || sync != 'R')
    fail("failure test: pin child did not reach barrier");
  if(chdir("/") < 0)
    fail("failure test: chdir back to root failed");

  // Ensure the ext2 recovery attempt fails in the staging phase after
  // FS_OP_MOUNT succeeded, and that the failed mount stays dead.
  int old_pid = must_findsrvpid("ext2d");
  if(kill(old_pid) < 0)
    fail("failure test: kill ext2d failed");
  (void)wait_restart("ext2d", old_pid);
  pause(10);
  if(open(xpath, O_RDONLY) >= 0)
    fail("ext2 mount became live despite failed recovery staging");
  int fat_root_fd = open(epath, O_RDONLY);
  if(fat_root_fd < 0)
    fail("nested fat32 child lost after failed parent recovery");
  close(fat_root_fd);

  // Release the pinned cwd and unwind the fat32 chain so enough VFS slots
  // become free for a second, successful recovery attempt.
  char wake = 'X';
  if(write(p2c[1], &wake, 1) != 1)
    fail("failure test: wake pin child failed");
  close(p2c[1]);
  close(c2p[0]);
  int wstatus = -1;
  if(wait(&wstatus) != pin_pid || wstatus != 0)
    fail("failure test: pin child failed");

  if(chdir(epath) < 0)
    fail("failure test: chdir nested fat32 root for cleanup failed");
  for(int i = 0; i < 95; i++){
    if(unlink(fchain) < 0)
      fail("failure test: unlink fat32 saturation dir failed");
    strip_last_component(fchain);
  }
  if(chdir("/") < 0)
    fail("failure test: chdir root after fat32 cleanup failed");
  if(umount(epath) < 0)
    fail("failure test: umount fat32 after failed recovery failed");

  // Retry recovery after resource pressure is released; the same mount must
  // recover cleanly without confused half-initialized state.
  int old_pid2 = must_findsrvpid("ext2d");
  if(kill(old_pid2) < 0)
    fail("failure test: second kill ext2d failed");
  int new_pid2 = wait_restart("ext2d", old_pid2);
  int recovered = 0;
  for(int i = 0; i < 100; i++){
    int fd = open(xpath, O_RDONLY);
    if(fd >= 0){
      close(fd);
      recovered = 1;
      break;
    }
    pause(1);
  }
  if(!recovered)
    fail("ext2 mount did not recover after resource pressure was released");
  char probe[MAXPATH];
  strcpy(probe, xpath);
  append_component(probe, "d");
  int dfd = open(probe, O_RDONLY);
  if(dfd < 0)
    fail("recovered ext2 skeleton directory not accessible");
  close(dfd);

  // Remove the ext2 chain while mounted, then unwind the xv6 chain.
  for(int i = 0; i < 95; i++){
    if(unlink(epath) < 0)
      fail("failure test: unlink ext2 saturation dir failed");
    strip_last_component(epath);
  }
  if(umount(xpath) < 0)
    fail("failure test: umount recovered ext2 mount failed");
  for(int i = 0; i < 95; i++){
    if(unlink(xpath) < 0)
      fail("failure test: unlink xv6 saturation dir failed");
    strip_last_component(xpath);
  }
  printf("OK\n");
  return new_pid2;
}

// Leave exactly 2 free VFS slots so recovery fails mid-way in vfs_skel_plan_build().
static int
test_plan_build_failure_rollback(void)
{
  printf("[7b] testing skeleton plan build failure rollback... ");
  if(NVNODE != 3 * NINODE || NDENTRY != NVNODE ||
     DENTRY_CACHE_PER_MNT <= 0 || NINODE < 4)
    fail("plan failure test: unexpected VFS resource constants");

  const int m = NINODE;
  const char *comp = "d";
  char xpath[MAXPATH];
  char epath[MAXPATH];
  char fchain[MAXPATH];
  memset(xpath, 0, sizeof(xpath));
  memset(epath, 0, sizeof(epath));
  memset(fchain, 0, sizeof(fchain));

  // Occupy every VFS vnode/dentry and backend node slot naturally:
  // xv6 root + (M-3) main dirs + 2 direct extra dirs,
  // ext2 root + (M-1) dirs (deepest is the fat32 mountpoint),
  // fat32 root + (M-1) dirs (deepest pinned by a child process cwd).
  for(int i = 0; i < m - 4; i++){
    append_component(xpath, comp);
    if(mkdir(xpath) < 0)
      fail("plan failure test: mkdir xv6 saturation chain failed");
  }
  append_component(xpath, "mnt");
  if(mkdir(xpath) < 0)
    fail("plan failure test: mkdir xv6 mountpoint failed");
  if(mount("ext2", xpath, 2) < 0)
    fail("plan failure test: mount ext2 on deep skeleton failed");

  strcpy(epath, xpath);
  for(int i = 0; i < m - 2; i++){
    append_component(epath, comp);
    if(mkdir(epath) < 0)
      fail("plan failure test: mkdir ext2 saturation chain failed");
  }
  append_component(epath, "fat");
  if(mkdir(epath) < 0)
    fail("plan failure test: mkdir ext2 mountpoint failed");
  if(mount("fat32", epath, 3) < 0)
    fail("plan failure test: mount fat32 on deep ext2 skeleton failed");

  if(mkdir("/x7b_0") < 0 || mkdir("/x7b_1") < 0)
    fail("plan failure test: mkdir xv6 extra leaves failed");

  if(chdir(epath) < 0)
    fail("plan failure test: chdir into nested fat32 root failed");
  for(int i = 0; i < m - 1; i++){
    append_rel_component(fchain, comp);
    if(mkdir(fchain) < 0)
      fail("plan failure test: mkdir fat32 saturation chain failed");
  }

  int p2c[2], c2p[2];
  if(pipe(p2c) < 0 || pipe(c2p) < 0)
    fail("plan failure test: pipe for fat32 leaf pin failed");
  int pin_pid = fork();
  if(pin_pid < 0)
    fail("plan failure test: fork fat32 leaf pin child failed");
  if(pin_pid == 0){
    close(p2c[1]);
    close(c2p[0]);
    if(chdir(fchain) < 0)
      exit(20);
    char ch = 'R';
    if(write(c2p[1], &ch, 1) != 1)
      exit(21);
    if(read(p2c[0], &ch, 1) != 1)
      exit(22);
    exit(0);
  }
  close(p2c[0]);
  close(c2p[1]);
  char sync = 0;
  if(read(c2p[0], &sync, 1) != 1 || sync != 'R')
    fail("plan failure test: pin child did not reach barrier");
  if(chdir("/") < 0)
    fail("plan failure test: chdir back to root failed");

  // Free exactly two VFS vnode/dentry slots (and two xv6 backend slots) while
  // keeping the pinned chains saturated.
  if(unlink("/x7b_0") < 0 || unlink("/x7b_1") < 0)
    fail("plan failure test: unlink xv6 extra leaves failed");

  // First crash must fail inside vfs_skel_plan_build after the first fresh
  // skeleton vnode allocation, and leave the mount dead.
  int old_pid = must_findsrvpid("ext2d");
  if(kill(old_pid) < 0)
    fail("plan failure test: kill ext2d failed");
  (void)wait_restart("ext2d", old_pid);
  pause(10);
  if(path_opens(xpath))
    fail("plan failure test: ext2 mount became live despite plan failure");
  if(!path_opens(epath))
    fail("plan failure test: nested fat32 child lost after failed parent recovery");

  // Release the pinned cwd and delete all but the first-level fat32 directory,
  // restoring exactly M free VFS vnode slots for the next recovery.
  char wake = 'X';
  if(write(p2c[1], &wake, 1) != 1)
    fail("plan failure test: wake pin child failed");
  close(p2c[1]);
  close(c2p[0]);
  int wstatus = -1;
  if(wait(&wstatus) != pin_pid || wstatus != 0)
    fail("plan failure test: pin child failed");

  if(chdir(epath) < 0)
    fail("plan failure test: chdir nested fat32 root for cleanup failed");
  for(int i = 0; i < m - 2; i++){
    if(unlink(fchain) < 0)
      fail("plan failure test: unlink fat32 saturation dir failed");
    strip_last_component(fchain);
  }
  if(chdir("/") < 0)
    fail("plan failure test: chdir root after fat32 cleanup failed");

  // Retry recovery with the fat32 mount still active. Success requires all M
  // VFS vnode slots (new root + M-1 fresh skeleton vnodes) and no leaks from
  // the failed staging attempt.
  int old_pid2 = must_findsrvpid("ext2d");
  if(kill(old_pid2) < 0)
    fail("plan failure test: second kill ext2d failed");
  int new_pid2 = wait_restart("ext2d", old_pid2);
  int recovered = 0;
  for(int i = 0; i < 100; i++){
    int fd = open(xpath, O_RDONLY);
    if(fd >= 0){
      close(fd);
      recovered = 1;
      break;
    }
    pause(1);
  }
  if(!recovered)
    fail("plan failure test: ext2 mount did not recover with fat32 retained");
  int fat_root_fd = open(epath, O_RDONLY);
  if(fat_root_fd < 0)
    fail("plan failure test: retained fat32 child mount unreachable");
  close(fat_root_fd);

  char probe[MAXPATH];
  strcpy(probe, epath);
  strip_last_component(probe);
  int deep_fd = open(probe, O_RDONLY);
  if(deep_fd < 0)
    fail("plan failure test: recovered ext2 deep skeleton dir inaccessible");
  close(deep_fd);

  char fkeep[MAXPATH];
  strcpy(fkeep, epath);
  append_component(fkeep, "d");
  int keep_fd = open(fkeep, O_RDONLY);
  if(keep_fd < 0)
    fail("plan failure test: retained fat32 first-level dir unreachable");
  close(keep_fd);
  char ffile[MAXPATH];
  strcpy(ffile, fkeep);
  append_component(ffile, "keep.txt");
  write_and_verify(ffile, "FAT32_KEEP_OK");
  if(unlink(ffile) < 0)
    fail("plan failure test: unlink retained fat32 data failed");

  // Complete cleanup: remove the remaining fat32 directory, unmount fat32,
  // then unwind the ext2 chain (freeing a backend slot for an ext2 file op)
  // and the xv6 saturation chain.
  if(unlink(fkeep) < 0)
    fail("plan failure test: unlink retained fat32 dir failed");
  if(umount(epath) < 0)
    fail("plan failure test: umount fat32 after recovery failed");
  for(int i = 0; i < m - 1; i++){
    if(unlink(epath) < 0)
      fail("plan failure test: unlink ext2 saturation dir failed");
    strip_last_component(epath);
  }
  char efile[MAXPATH];
  strcpy(efile, xpath);
  append_component(efile, "ext2_probe");
  write_and_verify(efile, "EXT2_ROOT_OK");
  if(unlink(efile) < 0)
    fail("plan failure test: unlink recovered ext2 root probe failed");
  if(umount(xpath) < 0)
    fail("plan failure test: umount recovered ext2 mount failed");
  for(int i = 0; i < m - 3; i++){
    if(unlink(xpath) < 0)
      fail("plan failure test: unlink xv6 saturation dir failed");
    strip_last_component(xpath);
  }
  printf("OK\n");
  return new_pid2;
}

static int
kill_ext2d_settled(void)
{
  int old_pid = must_findsrvpid("ext2d");
  if(kill(old_pid) < 0)
    fail("kill ext2d failed");
  int new_pid = wait_restart("ext2d", old_pid);
  pause(2);
  if(must_findsrvpid("ext2d") != new_pid)
    fail("restarted ext2d pid flapped before settling");
  return new_pid;
}

static int
test_delayed_restart_after_umount(void)
{
  printf("[8/9] testing explicit umount before delayed RESTART is not recreated... ");

  // Reset the rapid-restart window, then raise ext2d's crash streak so init's
  // existing backoff deterministically delays the replacement daemon (and its
  // readiness PING + RESTART notification) by 8 ticks.
  pause(55);
  for(int i = 0; i < 4; i++)
    (void)kill_ext2d_settled();

  if(mkdir("/mnt") < 0)
    fail("delayed RESTART test: mkdir /mnt failed");
  if(mount("ext2", "/mnt", 2) < 0)
    fail("delayed RESTART test: mount ext2 failed");
  write_and_verify("/mnt/e_pre", "EXT2_DELAYED_OK");

  int old_pid = must_findsrvpid("ext2d");
  if(kill(old_pid) < 0)
    fail("delayed RESTART test: kill ext2d failed");

  int gone = 0;
  for(int i = 0; i < 30; i++){
    if(findsrvpid("ext2d") <= 0){
      gone = 1;
      break;
    }
    pause(1);
  }
  if(!gone)
    fail("delayed RESTART test: ext2d did not exit");
  if(findsrvpid("ext2d") > 0)
    fail("delayed RESTART test: replacement spawned before explicit umount");
  if(umount("/mnt") < 0)
    fail("delayed RESTART test: explicit umount during backoff failed");
  if(findsrvpid("ext2d") > 0)
    fail("delayed RESTART test: replacement spawned during explicit umount");

  int new_pid = wait_restart("ext2d", old_pid);
  pause(10);
  if(mount("ext2", "/mnt", 2) < 0)
    fail("delayed RESTART test: mount was auto-recreated or explicit mount failed");
  verify_read_exact("/mnt/e_pre", "EXT2_DELAYED_OK");
  if(unlink("/mnt/e_pre") < 0 || umount("/mnt") < 0 || unlink("/mnt") < 0)
    fail("delayed RESTART test: cleanup failed");

  // Let the crash streak window expire before any later ext2 activity.
  pause(55);
  printf("OK\n");
  return new_pid;
}

// ---- VFS Edge Cases & Multi-Service Avalanche Recovery ----

static void
test_vfs_mount_getdents_and_concurrent_recovery(int *ext2_pid_io, int *blk_pid_io)
{
  printf("[8b] testing short getdents, overlapping mount/dotdot, and concurrent blk+ext2 crash... ");

  // 1. M-12: getdents() with 1..16 byte buffer must return -1 (not false EOF 0),
  //    while 0-byte buffer still returns 0.
  int dfd = open("/", O_RDONLY);
  if(dfd < 0)
    fail("[8b] open / failed");
  char tiny[16];
  if(getdents(dfd, tiny, 0) != 0)
    fail("[8b] getdents(0) did not return 0");
  if(getdents(dfd, tiny, sizeof(tiny)) != -1)
    fail("[8b] getdents(16) did not return -1");
  close(dfd);

  // 2. H-05: reject mounting over an ancestor whose subtree holds a mount,
  //    and ensure '..' from a covered subtree descends into the mounted root.
  if(mkdir("/ov") < 0 || mkdir("/ov/sub") < 0)
    fail("[8b] mkdir /ov/sub failed");
  if(mount("ext2", "/ov/sub", 2) < 0)
    fail("[8b] mount ext2 on /ov/sub failed");
  if(mount("fat32", "/ov", 3) >= 0)
    fail("[8b] overlapping ancestor mount on /ov unexpectedly succeeded");
  if(umount("/ov/sub") < 0)
    fail("[8b] umount /ov/sub failed");

  // Park child in /ov/sub before mounting ext2 on /ov to test ".." across mount.
  int p2c[2], c2p[2];
  if(pipe(p2c) < 0 || pipe(c2p) < 0)
    fail("[8b] pipe failed");
  int pid = fork();
  if(pid < 0)
    fail("[8b] fork dotdot child failed");
  if(pid == 0){
    close(p2c[1]);
    close(c2p[0]);
    if(chdir("/ov/sub") < 0)
      exit(1);
    char ok = 'R';
    if(write(c2p[1], &ok, 1) != 1)
      exit(2);
    char go = 0;
    if(read(p2c[0], &go, 1) != 1)
      exit(3);
    int pfd = open("..", O_RDONLY);
    if(pfd < 0)
      exit(4);
    struct stat pst;
    if(fstat(pfd, &pst) < 0 || pst.dev != 2)
      exit(5);
    close(pfd);
    exit(0);
  }
  close(p2c[0]);
  close(c2p[1]);
  char ready = 0;
  if(read(c2p[0], &ready, 1) != 1 || ready != 'R')
    fail("[8b] dotdot child did not reach /ov/sub");
  if(mount("ext2", "/ov", 2) < 0)
    fail("[8b] mount ext2 on /ov failed");
  char go = 'G';
  if(write(p2c[1], &go, 1) != 1)
    fail("[8b] signal dotdot child failed");
  close(p2c[1]);
  close(c2p[0]);
  int st = -1;
  if(wait(&st) != pid || st != 0)
    fail("[8b] '..' from covered subtree escaped into shadowed underlying dir");
  if(umount("/ov") < 0 || unlink("/ov/sub") < 0 || unlink("/ov") < 0)
    fail("[8b] cleanup /ov failed");

  // 3. H-08: concurrent virtio_diskd + ext2d crash must still auto-recover
  //    the active ext2 mount once virtio_diskd finishes restarting.
  if(mkdir("/mnt") < 0)
    fail("[8b] mkdir /mnt failed");
  if(mount("ext2", "/mnt", 2) < 0)
    fail("[8b] mount ext2 for concurrent crash failed");
  write_and_verify("/mnt/conc_ok", "CONC_BLK_EXT2_OK_88");

  int old_blk = must_findsrvpid("virtio_diskd");
  int old_ext2 = must_findsrvpid("ext2d");
  if(kill(old_blk) < 0 || kill(old_ext2) < 0)
    fail("[8b] concurrent kill virtio_diskd + ext2d failed");

  int new_blk = wait_restart("virtio_diskd", old_blk);
  int new_ext2 = wait_restart("ext2d", old_ext2);
  int recovered = 0;
  for(int tries = 0; tries < 60; tries++){
    int fd = open("/mnt/conc_ok", O_RDONLY);
    if(fd >= 0){
      char buf[32];
      int n = read(fd, buf, sizeof(buf) - 1);
      close(fd);
      if(n == (int)strlen("CONC_BLK_EXT2_OK_88")){
        buf[n] = '\0';
        if(strcmp(buf, "CONC_BLK_EXT2_OK_88") == 0){
          recovered = 1;
          break;
        }
      }
    }
    pause(2);
  }
  if(!recovered)
    fail("[8b] ext2 mount remained dead after concurrent virtio_diskd + ext2d crash");

  if(unlink("/mnt/conc_ok") < 0 || umount("/mnt") < 0 || unlink("/mnt") < 0)
    fail("[8b] cleanup after concurrent crash failed");

  *ext2_pid_io = new_ext2;
  *blk_pid_io = new_blk;
  printf("OK\n");
}

static void
test_multi_service_avalanche_recovery(int *ext2_pid_io, int *fat32_pid_io,
                                      int *consoled_pid_io, int *uart_pid_io,
                                      int *blk_pid_io, int *xv6_pid_io)
{
  printf("[8c] testing multi-service multi-wave avalanche recovery... ");

  // Expire prior rapid-restart windows from [8b] so all 4 avalanche waves
  // exercise a fresh multi-layer burst across storage and console stacks.
  pause(55);

  write_and_verify("/av_root", "AVALANCHE_ROOT_PRE_OK");
  if(mkdir("/mnt") < 0 || mount("ext2", "/mnt", 2) < 0)
    fail("[8c] mount ext2 on /mnt failed");
  write_and_verify("/mnt/av_ext2", "AVALANCHE_EXT2_PRE_OK");
  if(mkdir("/mnt/sub") < 0 || mount("fat32", "/mnt/sub", 3) < 0)
    fail("[8c] nested mount fat32 on /mnt/sub failed");
  write_and_verify("/mnt/sub/AV_FAT.TXT", "AVALANCHE_FAT32_PRE_OK");

  int cur_blk  = must_findsrvpid("virtio_diskd");
  int cur_xv6  = must_findsrvpid("xv6fsd");
  int cur_ext2 = must_findsrvpid("ext2d");
  int cur_fat  = must_findsrvpid("fat32d");
  int cur_uart = must_findsrvpid("uartd");
  int cur_con  = must_findsrvpid("consoled");

  // Wave 1: concurrent 6-service crash across driver + FS + console tiers.
  if(kill(cur_blk) < 0 || kill(cur_xv6) < 0 || kill(cur_ext2) < 0 ||
     kill(cur_fat) < 0 || kill(cur_uart) < 0 || kill(cur_con) < 0)
    fail("[8c] wave 1 concurrent 6-service kill failed");

  // Wave 2 (mid-recovery): kill leaf drivers and any already-ready upper
  // services as soon as virtio_diskd and uartd reappear while upper tiers
  // are probing / remounting.
  cur_blk  = wait_restart("virtio_diskd", cur_blk);
  cur_uart = wait_restart("uartd", cur_uart);
  {
    int p;
    if((p = findsrvpid("xv6fsd")) > 0 && p != cur_xv6){ cur_xv6 = p; (void)kill(p); }
    if((p = findsrvpid("ext2d")) > 0 && p != cur_ext2){ cur_ext2 = p; (void)kill(p); }
    if((p = findsrvpid("fat32d")) > 0 && p != cur_fat){ cur_fat = p; (void)kill(p); }
    if((p = findsrvpid("consoled")) > 0 && p != cur_con){ cur_con = p; (void)kill(p); }
  }
  if(kill(cur_blk) < 0 || kill(cur_uart) < 0)
    fail("[8c] wave 2 mid-recovery driver kill failed");

  // Wave 3 (mid-recovery): let leaf drivers come up + 1 tick of upper-tier
  // probing/remounting, then kill leaf drivers + any ready upper services.
  cur_blk  = wait_restart("virtio_diskd", cur_blk);
  cur_uart = wait_restart("uartd", cur_uart);
  pause(1);
  if(kill(cur_blk) < 0 || kill(cur_uart) < 0)
    fail("[8c] wave 3 mid-recovery driver kill failed");
  {
    int p;
    if((p = findsrvpid("xv6fsd")) > 0 && p != cur_xv6){ cur_xv6 = p; (void)kill(p); }
    if((p = findsrvpid("ext2d")) > 0 && p != cur_ext2){ cur_ext2 = p; (void)kill(p); }
    if((p = findsrvpid("fat32d")) > 0 && p != cur_fat){ cur_fat = p; (void)kill(p); }
    if((p = findsrvpid("consoled")) > 0 && p != cur_con){ cur_con = p; (void)kill(p); }
  }

  // Wave 4: converge all 6 services, then fire one final full 6-service wave.
  cur_blk  = wait_restart("virtio_diskd", cur_blk);
  cur_uart = wait_restart("uartd", cur_uart);
  cur_xv6  = wait_restart("xv6fsd", cur_xv6);
  cur_ext2 = wait_restart("ext2d", cur_ext2);
  cur_fat  = wait_restart("fat32d", cur_fat);
  cur_con  = wait_restart("consoled", cur_con);

  if(kill(cur_blk) < 0 || kill(cur_xv6) < 0 || kill(cur_ext2) < 0 ||
     kill(cur_fat) < 0 || kill(cur_uart) < 0 || kill(cur_con) < 0)
    fail("[8c] wave 4 full 6-service kill failed");

  int fin_blk  = wait_restart("virtio_diskd", cur_blk);
  int fin_uart = wait_restart("uartd", cur_uart);
  int fin_con  = wait_restart("consoled", cur_con);
  int fin_xv6  = wait_restart("xv6fsd", cur_xv6);
  int fin_ext2 = wait_restart("ext2d", cur_ext2);
  int fin_fat  = wait_restart("fat32d", cur_fat);

  // Verify root (/), /mnt (ext2), and nested /mnt/sub (fat32) all auto-recover
  // cleanly with intact pre-avalanche data and writable post-avalanche state.
  wait_path_ready("/av_root", "[8c] root / did not auto-recover after avalanche");
  wait_path_ready("/mnt/av_ext2", "[8c] /mnt ext2 did not auto-recover after avalanche");
  wait_path_ready("/mnt/sub/AV_FAT.TXT", "[8c] nested /mnt/sub fat32 did not auto-recover after avalanche");

  verify_read_exact("/av_root", "AVALANCHE_ROOT_PRE_OK");
  verify_read_exact("/mnt/av_ext2", "AVALANCHE_EXT2_PRE_OK");
  verify_read_exact("/mnt/sub/AV_FAT.TXT", "AVALANCHE_FAT32_PRE_OK");

  write_and_verify("/av_root2", "AVALANCHE_ROOT_POST_OK");
  write_and_verify("/mnt/av_ext2_2", "AVALANCHE_EXT2_POST_OK");
  write_and_verify("/mnt/sub/AV_FAT2.TXT", "AVALANCHE_FAT32_POST_OK");

  struct stat cst;
  if(fstat(0, &cst) < 0 || cst.type != T_DEVICE)
    fail("[8c] console fstat(0) failed after avalanche");

  if(unlink("/mnt/sub/AV_FAT.TXT") < 0 ||
     unlink("/mnt/sub/AV_FAT2.TXT") < 0 ||
     umount("/mnt/sub") < 0 ||
     unlink("/mnt/sub") < 0)
    fail("[8c] cleanup nested fat32 failed");
  if(unlink("/mnt/av_ext2") < 0 ||
     unlink("/mnt/av_ext2_2") < 0 ||
     umount("/mnt") < 0 ||
     unlink("/mnt") < 0)
    fail("[8c] cleanup ext2 failed");
  if(unlink("/av_root") < 0 || unlink("/av_root2") < 0)
    fail("[8c] cleanup root probes failed");

  // Wait one full restart-streak window to confirm no post-avalanche flaps.
  pause(55);
  if(must_findsrvpid("virtio_diskd") != fin_blk ||
     must_findsrvpid("uartd") != fin_uart ||
     must_findsrvpid("consoled") != fin_con ||
     must_findsrvpid("xv6fsd") != fin_xv6 ||
     must_findsrvpid("ext2d") != fin_ext2 ||
     must_findsrvpid("fat32d") != fin_fat)
    fail("[8c] service PID flapped after avalanche recovery");

  *ext2_pid_io = fin_ext2;
  *fat32_pid_io = fin_fat;
  *consoled_pid_io = fin_con;
  *uart_pid_io = fin_uart;
  *blk_pid_io = fin_blk;
  *xv6_pid_io = fin_xv6;
  printf("[8c] multi-service avalanche recovery OK (waves=4 svcs=6)\n");
}

// ---- Post-Recovery Clean-State Audit ----

static void
verify_post_recovery_clean_state(int vfsd_pid, int ext2_pid, int fat32_pid,
                                 int consoled_pid, int uart_pid,
                                 int blk_pid, int xv6_pid, int timerd_pid)
{
  printf("[9/9] verifying post-recovery clean state... ");

  if(must_findsrvpid("vfsd") != vfsd_pid)
    fail("vfsd pid changed unexpectedly across backend/driver crashes");
  if(must_findsrvpid("ext2d") != ext2_pid ||
     must_findsrvpid("fat32d") != fat32_pid ||
     must_findsrvpid("consoled") != consoled_pid ||
     must_findsrvpid("uartd") != uart_pid ||
     must_findsrvpid("virtio_diskd") != blk_pid ||
     must_findsrvpid("xv6fsd") != xv6_pid ||
     must_findsrvpid("timerd") != timerd_pid)
    fail("restarted service pid flapped after recovery");

  const char *stale_paths[] = {
    "/mnt", "/fat", "/rec_root_check", "/rec_root_up",
    "/rec_blk_root", "/rec_xv6_pre", "/rec_xv6_post",
    "/rec_xv6_orphan", "/rec_xv6_sub"
  };
  for(int i = 0; i < (int)(sizeof(stale_paths) / sizeof(stale_paths[0])); i++){
    if(open(stale_paths[i], O_RDONLY) >= 0)
      fail("leftover probe or mountpoint remained on root after recovery");
  }

  // Confirm fresh concurrent mount/I/O/umount/unlink succeeds cleanly across
  // all recovered filesystems with zero lingering dcache or mtable pins.
  if(mkdir("/mnt") < 0 || mkdir("/fat") < 0)
    fail("clean-state mkdir /mnt or /fat failed");
  if(mount("ext2", "/mnt", 2) < 0 || mount("fat32", "/fat", 3) < 0)
    fail("clean-state mount ext2/fat32 failed");
  write_and_verify("/mnt/clean_ext2", "CLEAN_EXT2_OK");
  write_and_verify("/fat/CLEAN.TXT", "CLEAN_FAT32_OK");
  if(unlink("/mnt/clean_ext2") < 0 || unlink("/fat/CLEAN.TXT") < 0)
    fail("clean-state probe unlink failed");
  if(umount("/mnt") < 0 || umount("/fat") < 0)
    fail("clean-state umount ext2/fat32 failed");
  if(unlink("/mnt") < 0 || unlink("/fat") < 0)
    fail("clean-state mountpoint unlink failed");

  struct stat st;
  if(fstat(0, &st) < 0 || st.type != T_DEVICE)
    fail("clean-state fstat(0) failed");

  printf("OK\n");
}

int
main(int argc, char *argv[])
{
  (void)argc;
  (void)argv;
  printf("=== svcrecovertest: start ===\n");
  cleanup_startup_probes();
  int vfsd_pid = must_findsrvpid("vfsd");
  int ext2_pid = test_ext2d_recovery();
  int fat32_pid = test_fat32d_active_mount_recovery();
  int consoled_pid = test_consoled_recovery();
  int uart_pid = test_uartd_recovery();
  int blk_pid = test_virtio_diskd_recovery();
  int xv6_pid = test_xv6fsd_recovery();
  int timerd_pid = test_timerd_recovery();
  ext2_pid = test_recovery_failure_rollback();
  ext2_pid = test_plan_build_failure_rollback();
  ext2_pid = test_delayed_restart_after_umount();
  test_vfs_mount_getdents_and_concurrent_recovery(&ext2_pid, &blk_pid);
  test_multi_service_avalanche_recovery(&ext2_pid, &fat32_pid,
                                        &consoled_pid, &uart_pid,
                                        &blk_pid, &xv6_pid);
  verify_post_recovery_clean_state(vfsd_pid, ext2_pid, fat32_pid,
                                   consoled_pid, uart_pid, blk_pid,
                                   xv6_pid, timerd_pid);
  printf("svcrecovertest: ALL_OK\n");
  exit(0);
}
