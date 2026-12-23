// SPDX-License-Identifier: BSD-2-Clause
//
// Comprehensive verification suite for microkernel user-space FD management:
//   1. Lowest-available FD allocation, NOFILE exhaustion & stdout redirection
//   2. Shared file offset across dup() and fork()
//   3. fork() followed by immediate parent exit() (HOOK_FORK/HOOK_EXIT race)
//   4. Pipe multi-writer EOF on crash/kill, broken pipe & 16 KiB streaming
//   5. Crash reclamation on open-unlinked files & bad-pointer resilience
//   6. Privilege & hook-spoofing isolation checks
//

#include "kernel/include/types.h"
#include "kernel/include/param.h"
#include "include/fs_param.h"
#include "include/stat.h"
#include "include/fcntl.h"
#include "kernel/include/ipc.h"
#include "abi/proc_hook_abi.h"
#include "abi/fs_abi.h"
#include "abi/vfs_abi.h"
#include "abi/exec_abi.h"
#include "user/lib/user.h"

static void
fail(const char *msg)
{
  printf("fdtest: FAIL: %s\n", msg);
  exit(1);
}

static void
test_lowest_fd_and_redir(void)
{
  printf("[1/6] lowest-fd allocation & redirection... ");

  int fds[NOFILE];
  int count = 0;
  for(int i = 0; i < NOFILE; i++){
    int fd = open("README", O_RDONLY);
    if(fd < 0)
      break;
    if(count > 0 && fd != fds[count - 1] + 1)
      fail("non-monotonic fd allocation");
    fds[count++] = fd;
  }
  if(count != NOFILE - 3)
    fail("unexpected free fd count (expected NOFILE - 3)");
  if(open("README", O_RDONLY) != -1)
    fail("open succeeded past NOFILE");

  int hole1 = fds[1];
  int hole2 = fds[4];
  if(close(hole1) != 0 || close(hole2) != 0)
    fail("close holes failed");

  int r1 = open("README", O_RDONLY);
  int r2 = dup(fds[0]);
  if(r1 != hole1 || r2 != hole2)
    fail("open/dup did not pick lowest available fd slots");

  for(int i = 0; i < count; i++){
    int fd = (i == 1) ? r1 : (i == 4) ? r2 : fds[i];
    if(close(fd) != 0)
      fail("cleanup close failed");
  }

  // Test shell-style close(1) + open() stdout redirection in child
  unlink("fd_redir");
  int pid = fork();
  if(pid < 0)
    fail("fork redir");
  if(pid == 0){
    close(1);
    int fd = open("fd_redir", O_CREATE | O_WRONLY | O_TRUNC);
    if(fd != 1)
      exit(2);
    printf("redir-%d-ok\n", 7319);
    exit(0);
  }
  int st = -1;
  wait(&st);
  if(st != 0)
    fail("redir child failed");

  int fd = open("fd_redir", O_RDONLY);
  if(fd < 0)
    fail("open fd_redir");
  char buf[32];
  memset(buf, 0, sizeof(buf));
  int n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  unlink("fd_redir");
  if(n != 14 || strcmp(buf, "redir-7319-ok\n") != 0)
    fail("redir content mismatch");

  printf("OK\n");
}

static void
test_shared_offset_dup_and_fork(void)
{
  printf("[2/6] shared file offset across dup() & fork()... ");

  unlink("fd_shared");
  int fd1 = open("fd_shared", O_CREATE | O_RDWR | O_TRUNC);
  if(fd1 < 0)
    fail("open fd_shared");
  int fd2 = dup(fd1);
  if(fd2 < 0)
    fail("dup fd1");

  if(write(fd1, "ABCD", 4) != 4)
    fail("write fd1");
  if(write(fd2, "EFGH", 4) != 4)
    fail("write fd2");

  int pid = fork();
  if(pid < 0)
    fail("fork shared");
  if(pid == 0){
    if(write(fd1, "IJKL", 4) != 4)
      exit(1);
    close(fd1);
    close(fd2);
    exit(0);
  }
  int st = -1;
  wait(&st);
  if(st != 0)
    fail("shared child failed");

  if(write(fd2, "MNOP", 4) != 4)
    fail("write fd2 after child");
  close(fd1);
  close(fd2);

  int rfd = open("fd_shared", O_RDONLY);
  int rfd2 = dup(rfd);
  char a[9], b[9];
  memset(a, 0, sizeof(a));
  memset(b, 0, sizeof(b));
  if(read(rfd, a, 8) != 8 || read(rfd2, b, 8) != 8)
    fail("alternating dup read failed");
  close(rfd);
  close(rfd2);
  unlink("fd_shared");

  if(strcmp(a, "ABCDEFGH") != 0 || strcmp(b, "IJKLMNOP") != 0)
    fail("shared offset readback mismatch");

  printf("OK\n");
}

static void
test_fork_parent_immediate_exit(void)
{
  printf("[3/6] fork() followed by immediate parent exit()... ");

  unlink("fd_orphan");
  int f = open("fd_orphan", O_CREATE | O_RDWR | O_TRUNC);
  if(f < 0 || write(f, "PERSIST!", 8) != 8)
    fail("setup fd_orphan");
  close(f);

  int res_pipe[2];
  if(pipe(res_pipe) < 0)
    fail("pipe res_pipe");

  int mid = fork();
  if(mid < 0)
    fail("fork mid");
  if(mid == 0){
    close(res_pipe[0]);
    int rfd = open("fd_orphan", O_RDONLY);
    if(rfd < 0)
      exit(1);

    int grand = fork();
    if(grand < 0)
      exit(1);
    if(grand > 0){
      // Parent exits IMMEDIATELY without closing or waiting; HOOK_EXIT(mid)
      // must drop mid's refcnt without invalidating grand's inherited FDs.
      exit(0);
    }

    // Grandchild waits for mid to fully exit, then reads inherited rfd.
    pause(3);
    char buf[16];
    memset(buf, 0, sizeof(buf));
    int n = read(rfd, buf, 8);
    close(rfd);
    if(n == 8 && strcmp(buf, "PERSIST!") == 0)
      write(res_pipe[1], "OK!", 3);
    else
      write(res_pipe[1], "BAD", 3);
    close(res_pipe[1]);
    exit(0);
  }

  close(res_pipe[1]);
  wait(0); // Reap mid right away

  char out[8];
  memset(out, 0, sizeof(out));
  int got = read(res_pipe[0], out, 3);
  close(res_pipe[0]);
  unlink("fd_orphan");

  if(got != 3 || strcmp(out, "OK!") != 0)
    fail("grandchild inherited fd broken after parent exit");

  // Give init a moment to reap reparented grandchild
  pause(1);
  printf("OK\n");
}

static void
test_pipe_eof_crash_and_streaming(void)
{
  printf("[4/6] pipe multi-writer crash EOF, broken pipe & 16KiB stream... ");

  // Part A: Multi-writer (dup + fork + page-fault crash) -> EOF only after last writer dies
  int p[2];
  if(pipe(p) < 0)
    fail("pipe A");
  int wdup = dup(p[1]);
  if(wdup < 0)
    fail("dup pipe write");

  int c1 = fork();
  if(c1 == 0){
    close(p[0]);
    close(wdup);
    write(p[1], "W1", 2);
    // Provoke deterministic illegal store fault (VA 0 is read-only text) without close()!
    volatile int *bad = (volatile int *)0;
    *bad = 0xdead;
    exit(99);
  }

  int c2 = fork();
  if(c2 == 0){
    close(p[0]);
    close(wdup);
    pause(2);
    write(p[1], "W2", 2);
    close(p[1]);
    exit(0);
  }

  close(p[1]);
  // wdup is still open in parent; wait for both children first
  wait(0);
  wait(0);

  char rbuf[16];
  memset(rbuf, 0, sizeof(rbuf));
  int n1 = read(p[0], rbuf, sizeof(rbuf));
  if(n1 != 4)
    fail("expected 4 bytes from W1+W2");

  // Close the very last write-end duplicate; next read MUST return 0 (EOF)
  close(wdup);
  int n2 = read(p[0], rbuf, sizeof(rbuf));
  if(n2 != 0)
    fail("expected 0-byte EOF after last writer closed");
  close(p[0]);

  // Part B: Broken pipe (read end closed -> write returns -1)
  if(pipe(p) < 0)
    fail("pipe B");
  close(p[0]);
  if(write(p[1], "x", 1) != -1)
    fail("write to broken pipe did not return -1");
  close(p[1]);

  // Part C: 16 KiB concurrent streaming with checksum verification
  if(pipe(p) < 0)
    fail("pipe C");
  const int TOTAL = 16384;
  int writer = fork();
  if(writer == 0){
    close(p[0]);
    uchar blk[333];
    int sent = 0;
    while(sent < TOTAL){
      int chunk = TOTAL - sent;
      if(chunk > (int)sizeof(blk))
        chunk = sizeof(blk);
      for(int i = 0; i < chunk; i++)
        blk[i] = (uchar)((sent + i) * 131 + 17);
      if(write(p[1], blk, chunk) != chunk)
        exit(1);
      sent += chunk;
    }
    close(p[1]);
    exit(0);
  }
  close(p[1]);
  int recvd = 0;
  uchar rblk[257];
  while(1){
    int r = read(p[0], rblk, sizeof(rblk));
    if(r < 0)
      fail("stream read error");
    if(r == 0)
      break;
    for(int i = 0; i < r; i++){
      uchar exp = (uchar)((recvd + i) * 131 + 17);
      if(rblk[i] != exp)
        fail("stream byte corruption");
    }
    recvd += r;
  }
  close(p[0]);
  int wst = -1;
  wait(&wst);
  if(wst != 0 || recvd != TOTAL)
    fail("stream total mismatch");

  // Part D: Single write > 2*PIPESIZE and > 4*PIPESIZE with >= 2 pre-parked
  // readers must drain all parked readers without parking writer on an empty pipe.
  if(pipe(p) < 0)
    fail("pipe D1");
  static uchar bigw[4 * PIPESIZE + 257];
  for(int i = 0; i < (int)sizeof(bigw); i++)
    bigw[i] = (uchar)(i * 73 + 19);

  for(int r = 0; r < 2; r++){
    int rpid = fork();
    if(rpid < 0)
      fail("fork pipe D1 reader");
    if(rpid == 0){
      close(p[1]);
      static uchar sub[PIPESIZE];
      int got = read(p[0], sub, PIPESIZE);
      close(p[0]);
      exit(got == PIPESIZE ? 0 : 1);
    }
  }
  // Let both readers park in WAIT_PIPE_READ inside vfsd before writing 2*PIPESIZE+1 B.
  pause(2);
  if(write(p[1], bigw, 2 * PIPESIZE + 1) != 2 * PIPESIZE + 1)
    fail("single write(2*PIPESIZE+1) with 2 parked readers failed");
  for(int r = 0; r < 2; r++){
    int rst = -1;
    wait(&rst);
    if(rst != 0)
      fail("parked reader in D1 did not get full PIPESIZE");
  }
  uchar tail = 0;
  if(read(p[0], &tail, 1) != 1 || tail != bigw[2 * PIPESIZE])
    fail("trailing byte after 2*PIPESIZE+1 write mismatch");
  close(p[1]);
  if(read(p[0], &tail, 1) != 0)
    fail("expected EOF after D1 close");
  close(p[0]);

  // 3 pre-parked readers + delayed reader draining tail of a single (4*PIPESIZE+257)B write.
  if(pipe(p) < 0)
    fail("pipe D2");
  for(int r = 0; r < 3; r++){
    int rpid = fork();
    if(rpid < 0)
      fail("fork pipe D2 pre-reader");
    if(rpid == 0){
      close(p[1]);
      static uchar sub[PIPESIZE];
      int got = read(p[0], sub, PIPESIZE);
      close(p[0]);
      exit(got == PIPESIZE ? 0 : 1);
    }
  }
  int drainer = fork();
  if(drainer < 0)
    fail("fork pipe D2 drainer");
  if(drainer == 0){
    close(p[1]);
    pause(4);
    static uchar sub[PIPESIZE];
    int tot = 0;
    while(tot < (int)sizeof(bigw) - 3 * PIPESIZE){
      int got = read(p[0], sub, sizeof(sub));
      if(got <= 0)
        exit(2);
      for(int i = 0; i < got; i++){
        if(sub[i] != bigw[3 * PIPESIZE + tot + i])
          exit(3);
      }
      tot += got;
    }
    close(p[0]);
    exit(0);
  }
  pause(2);
  if(write(p[1], bigw, sizeof(bigw)) != (int)sizeof(bigw))
    fail("single write(4*PIPESIZE+257) across 3 parked readers + drainer failed");
  close(p[1]);
  close(p[0]);
  for(int r = 0; r < 4; r++){
    int rst = -1;
    wait(&rst);
    if(rst != 0)
      fail("pipe D2 reader/drainer failed");
  }

  printf("OK\n");
}

static void
test_unlinkopen_crash_and_badptr(void)
{
  printf("[5/6] crash cleanup on unlinked open files & bad pointers... ");

  char block[512];
  memset(block, 'Z', sizeof(block));

  // 24 rounds > NINODE/3: if crashed processes leaked vfiles/vnodes/inodes,
  // either NFILE, NINODE, or FSSIZE would exhaust.
  for(int iter = 0; iter < 24; iter++){
    int pid = fork();
    if(pid < 0)
      fail("fork crash iter");
    if(pid == 0){
      int fd = open("fd_crash_tmp", O_CREATE | O_RDWR | O_TRUNC);
      if(fd < 0)
        exit(2);
      for(int b = 0; b < 8; b++){
        if(write(fd, block, sizeof(block)) != sizeof(block))
          exit(3);
      }
      if(unlink("fd_crash_tmp") != 0)
        exit(4);
      // Crash with fd still open!
      volatile int *null_wr = (volatile int *)0;
      *null_wr = iter;
      exit(5);
    }
    int st = 0;
    wait(&st);
    if(st != -1)
      fail("expected crashed child exit status -1");
  }

  // Bad pointer checks (must return -1 cleanly without faulting caller)
  if(open((const char *)0xffffffffffff0000ULL, O_RDONLY) != -1)
    fail("open kernel/high bad ptr");
  int fd = open("README", O_RDONLY);
  if(fd < 0)
    fail("open README");
  if(read(fd, (void *)0, 16) != -1)
    fail("read into read-only text VA 0 must fail");
  if(read(fd, (void *)0xffffffffffff0000ULL, 16) != -1)
    fail("read into invalid high VA must fail");
  if(fstat(fd, (struct stat *)0) != -1)
    fail("fstat into read-only text VA 0 must fail");
  close(fd);

  if(pipe((int *)0) != -1)
    fail("pipe into read-only text VA 0 must fail");
  if(chdir((const char *)0xffffffffffff0000ULL) != -1)
    fail("chdir bad ptr must fail");
  if(mkdir((const char *)0xffffffffffff0000ULL) != -1)
    fail("mkdir bad ptr must fail");
  if(mknod((const char *)0xffffffffffff0000ULL, 1, 0) != -1)
    fail("mknod bad ptr must fail");
  if(unlink((const char *)0xffffffffffff0000ULL) != -1)
    fail("unlink bad ptr must fail");
  if(link("README", (const char *)0xffffffffffff0000ULL) != -1)
    fail("link bad ptr must fail");
  if(mount("ext2", (const char *)0xffffffffffff0000ULL, 2) != -1)
    fail("mount bad ptr must fail");
  if(umount((const char *)0xffffffffffff0000ULL) != -1)
    fail("umount bad ptr must fail");

  printf("OK\n");
}

static void
test_privilege_isolation(void)
{
  printf("[6/6] privilege & hook-spoofing isolation... ");

  int vcap = vfs_cap();
  if(vcap < 0 || vcap != ipc_cap_find(CAP_NAME_VFSD))
    fail("failed to resolve CAP_NAME_VFSD");

  if(fork_svc() != -1)
    fail("ordinary process allowed fork_svc()");
  if(proc_hook_register(vcap) != -1)
    fail("ordinary process allowed proc_hook_register()");
  if(proc_hook_unregister() != -1)
    fail("ordinary process allowed proc_hook_unregister()");
  if(exec_bind(vcap) != -1)
    fail("ordinary process allowed exec_bind()");

  int priv_ep = ipc_ep_create();
  int priv_r = (priv_ep >= 0) ? ipc_cap_mint(priv_ep, CAP_R, 0) : -1;
  if(priv_ep < 0 || priv_r < 0)
    fail("failed to create local CAP_R for hook privilege test");
  if(proc_hook_register(priv_r) != -1)
    fail("ordinary process allowed proc_hook_register(CAP_R)");
  if(exec_bind(priv_r) != -1)
    fail("ordinary process allowed exec_bind(CAP_R)");
  ipc_close(priv_r);
  ipc_close(priv_ep);

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = EXEC_OP_OPEN;
  req.data[0] = 1;
  if(ipc_call(vcap, &req, &resp) != EIPC_OK || resp.status != -1)
    fail("spoofed EXEC_OP_OPEN was not rejected");
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = PROC_HOOK_EXIT;
  req.data[0] = 1; // Attempt to wipe init's FDs!
  if(ipc_call(vcap, &req, &resp) != EIPC_OK || resp.status != -1)
    fail("spoofed PROC_HOOK_EXIT was not rejected");

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = PROC_HOOK_FORK;
  req.data[0] = 1;
  req.data[1] = getpid();
  if(ipc_call(vcap, &req, &resp) != EIPC_OK || resp.status != -1)
    fail("spoofed PROC_HOOK_FORK was not rejected");
  if(ipc_notify(vcap, VFS_NOTIFY_CONSOLE_RX) != EIPC_PERM)
    fail("ordinary process allowed ipc_notify() on CAP_W-only CAP_NAME_VFSD");

  int bpid = fork();
  if(bpid < 0)
    fail("fork for /boot exec isolation check failed");
  if(bpid == 0){
    char *bargv[] = { "init", 0 };
    if(exec("/boot/init", bargv) != -1)
      exit(2);
    if(exec("/boot/vfsd", bargv) != -1)
      exit(3);
    exit(0);
  }
  int bst = -1;
  if(wait(&bst) != bpid || bst != 0)
    fail("ordinary process bypassed vfsd into /boot initramfs");

  printf("OK\n");
}

static void
test_direct_data_plane_and_isolation(void)
{
  printf("[7/7] direct FS data-plane badge isolation & unified OFD offset... ");

  const char *fname = "fd_dp_test";
  int vcap = vfs_cap();
  if(vcap < 0)
    fail("vfs_cap() failed");
  unlink(fname);

  int wfd = open(fname, O_CREATE | O_WRONLY | O_TRUNC);
  if(wfd < 0)
    fail("open fd_dp_test for write");

  // 1. Direct fast-path write ("ABCD", off 0 -> 4)
  if(write(wfd, "ABCD", 4) != 4)
    fail("direct fast-path write 1");

  // 2. Explicit slow-path VFS_OP_WRITE ("EFGH", must share FS-side OFD off 4 -> 8)
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_WRITE;
  req.data[0] = (uint64)wfd;
  req.data[1] = 4;
  grant.va = (uint64)"EFGH";
  grant.len = 4;
  grant.flags = IPC_GRANT_R;
  if(ipc_call_grant(vcap, &req, &resp, &grant, 1) != EIPC_OK || resp.status != 4)
    fail("slow-path VFS_OP_WRITE failed");

  // 3. Direct fast-path write again ("IJ", must append at off 8 -> 10)
  if(write(wfd, "IJ", 2) != 2)
    fail("direct fast-path write 2");

  // 4. Acquire the user data-plane capability slot and verify strict privilege boundary
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_DATA_CAP;
  req.data[0] = VFS_FS_XV6;
  req.data[1] = 0;
  if(ipc_call_caps(vcap, &req, &resp, 1) != EIPC_OK || resp.status < 0)
    fail("VFS_OP_DATA_CAP failed");
  int dcap = resp.status;

  if(ipc_notify(dcap, 1) != EIPC_PERM)
    fail("data_cap allowed ipc_notify");
  if(ipc_cap_mint(dcap, CAP_W, 1) != EIPC_PERM)
    fail("data_cap allowed badge/cap derivation");

  const uint64 forbidden_ops[] = {
    FS_OP_PING, FS_OP_MOUNT, FS_OP_UNMOUNT, FS_OP_LOOKUP, FS_OP_CREATE,
    FS_OP_MKNOD, FS_OP_UNLINK, FS_OP_LINK, FS_OP_READ, FS_OP_READDIR,
    FS_OP_WRITE, FS_OP_STAT, FS_OP_TRUNC, FS_OP_FORGET, FS_OP_FSCK,
    FS_OP_OFD_OPEN, FS_OP_OFD_DUP, FS_OP_OFD_CLOSE, FS_OP_OFD_FORK,
    FS_OP_OFD_EXIT, FS_OP_OFD_READ, FS_OP_OFD_WRITE
  };
  for(uint i = 0; i < sizeof(forbidden_ops) / sizeof(forbidden_ops[0]); i++){
    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.tag = forbidden_ops[i];
    req.data[0] = 1;
    if(ipc_call(dcap, &req, &resp) != EIPC_OK || resp.status != EIPC_PERM)
      fail("data_cap allowed control-plane FS_OP");
  }

  // Write-only FD must reject direct FS_OP_DATA_READ
  char buf[16];
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = FS_OP_DATA_READ;
  req.data[0] = (uint64)wfd;
  req.data[1] = 2;
  grant.va = (uint64)buf;
  grant.len = 2;
  grant.flags = IPC_GRANT_W;
  if(ipc_call_grant(dcap, &req, &resp, &grant, 1) != EIPC_OK ||
     resp.status != FS_ERR_INVAL)
    fail("write-only FD allowed direct FS_OP_DATA_READ");

  close(wfd);

  // Closed FD must reject direct FS_OP_DATA_WRITE with FS_ERR_BADF
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = FS_OP_DATA_WRITE;
  req.data[0] = (uint64)wfd;
  req.data[1] = 2;
  grant.va = (uint64)"ZZ";
  grant.len = 2;
  grant.flags = IPC_GRANT_R;
  if(ipc_call_grant(dcap, &req, &resp, &grant, 1) != EIPC_OK ||
     resp.status != FS_ERR_BADF)
    fail("closed FD allowed direct FS_OP_DATA_WRITE");

  // 5. Verify mixed direct/slow/dup read offset continuity ("ABCDEFGHIJ")
  int rfd = open(fname, O_RDONLY);
  if(rfd < 0)
    fail("reopen fd_dp_test for read");

  // Read-only FD must reject direct FS_OP_DATA_WRITE
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = FS_OP_DATA_WRITE;
  req.data[0] = (uint64)rfd;
  req.data[1] = 1;
  grant.va = (uint64)"Z";
  grant.len = 1;
  grant.flags = IPC_GRANT_R;
  if(ipc_call_grant(dcap, &req, &resp, &grant, 1) != EIPC_OK ||
     resp.status != FS_ERR_INVAL)
    fail("read-only FD allowed direct FS_OP_DATA_WRITE");

  memset(buf, 0, sizeof(buf));
  if(read(rfd, buf, 3) != 3)
    fail("direct fast-path read 1");

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_READ;
  req.data[0] = (uint64)rfd;
  req.data[1] = 4;
  grant.va = (uint64)(buf + 3);
  grant.len = 4;
  grant.flags = IPC_GRANT_W;
  if(ipc_call_grant(vcap, &req, &resp, &grant, 1) != EIPC_OK || resp.status != 4)
    fail("slow-path VFS_OP_READ failed");

  int rfd2 = dup(rfd);
  if(rfd2 < 0)
    fail("dup rfd");
  if(read(rfd2, buf + 7, 3) != 3)
    fail("direct fast-path read via dup fd");
  if(memcmp(buf, "ABCDEFGHIJ", 10) != 0)
    fail("mixed fast/slow/dup payload mismatch");
  if(read(rfd, buf, 1) != 0)
    fail("expected EOF after 10 bytes");

  close(rfd2);
  close(rfd);
  unlink(fname);
  printf("OK\n");
}

int
main(void)
{
  printf("=== fdtest: microkernel centralized-vfsd FD suite ===\n");
  test_lowest_fd_and_redir();
  test_shared_offset_dup_and_fork();
  test_fork_parent_immediate_exit();
  test_pipe_eof_crash_and_streaming();
  test_unlinkopen_crash_and_badptr();
  test_privilege_isolation();
  test_direct_data_plane_and_isolation();
  printf("ALL FDTESTS PASSED [TOKEN:FD_CENTRAL_VFSD_OK_9481]\n");
  exit(0);
}
