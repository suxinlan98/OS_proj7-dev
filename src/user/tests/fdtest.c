// SPDX-License-Identifier: BSD-2-Clause
//
// Comprehensive verification suite for microkernel user-space FD management:
//   1. Lowest-available FD allocation, NOFILE exhaustion & stdout redirection
//   2. Shared file offset across dup() and fork()
//   3. fork() followed by immediate parent exit() (HOOK_FORK/HOOK_EXIT race)
//   4. Pipe multi-writer EOF on crash/kill, broken pipe & 16 KiB streaming
//   5. Crash reclamation on open-unlinked files & bad-pointer resilience
//   6. Privilege & hook-spoofing isolation checks
//   6b. heap_base sbrk floor & unmapped stack guard page enforcement
//   7. Async VFS multi-backend concurrency, non-blocking fsck/mount & shared-FD order
//   8. Dynamic page-pooled vfiles/pipes & physical page reclamation
//   9. POSIX ETXTBSY mutual exclusion between writable FDs and streaming exec
//

#include "kernel/include/types.h"
#include "kernel/include/param.h"
#include "kernel/include/elf.h"
#include "include/fs_param.h"
#include "include/stat.h"
#include "include/fcntl.h"
#include "kernel/include/ipc.h"
#include "kernel/include/syscall.h"
#include "abi/pm_abi.h"
#include "abi/srv_abi.h"
#include "abi/vfs_abi.h"
#include "user/lib/user.h"

// ---- Basic FD Allocation, Shared Offsets & Fork Lifecycle ----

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

// ---- Pipe Semantics, Crash Reclamation & Pointer Safety ----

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

// ---- Privilege Isolation, Service Directory & Exec OOM ----

static void
test_privilege_isolation(void)
{
  printf("[6/6] privilege, PM/VFS badge isolation & mid-exec OOM... ");

  int vcap = vfs_cap();
  if(vcap < 0 || vcap != ipc_cap_find(CAP_NAME_VFSD))
    fail("failed to resolve CAP_NAME_VFSD");
  int pcap = procd_cap();
  if(pcap < 0 || pcap != ipc_cap_find(CAP_NAME_PROCD))
    fail("failed to resolve CAP_NAME_PROCD");
  int scap = srvd_cap();
  if(scap < 0 || scap != ipc_cap_find(CAP_NAME_SRVD))
    fail("failed to resolve CAP_NAME_SRVD");

  int pm_pid = findsrvpid("procd");
  if(pm_pid <= 1)
    fail("failed to resolve live procd PID");
  if(kill(1) != -1 || kill(pm_pid) != -1)
    fail("ordinary process allowed to kill init or procd");

  // Privileged kernel task/VM/PM syscalls must be strictly rejected for ordinary users.
  if(fork_frozen(0, 0) != -1 || fork_frozen(0, FORK_CLEAN_CAPS) != -1 ||
     proc_create() != -1)
    fail("ordinary process allowed direct fork_frozen() / proc_create()");
  if(proc_fork_cfg(0x2, 0, 0, 0) != -1 ||
     proc_fork_cfg(FORK_CLEAN_CAPS | 0x2, 0, 0, 0) != -1 ||
     proc_fork_cfg(0x100, 0, 0, 0) != -1)
    fail("procd accepted invalid proc_fork_cfg flags");
  if(proc_resume(1, 0) != -1 || proc_resume(getpid(), 0) != -1)
    fail("ordinary process allowed proc_resume()");
  if(ipc_cap_grant(0, getpid(), vcap, CAP_W, 0, 0) != -1)
    fail("ordinary process allowed ipc_cap_grant()");
  struct proc_priv priv;
  memset(&priv, 0, sizeof(priv));
  priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_TASK | SYSCALL_MASK_PM;
  if(proc_set_priv(getpid(), &priv) != -1 || proc_set_priv(1, &priv) != -1)
    fail("ordinary process allowed proc_set_priv()");
  struct proc_exit_event ev;
  if(proc_reap(&ev, 1) != -1)
    fail("ordinary process allowed proc_reap()");
  if(proc_set_tier(0, 10) != -1 || proc_set_tier(1, 10) != -1 ||
     proc_kill(getpid()) != -1 || proc_abort(getpid()) != -1)
    fail("ordinary process allowed privileged proc_* control");
  if(proc_vm_reset(1) != -1 || proc_vm_alloc(1, 0, 4096, PROC_VM_PROT_READ) != -1 ||
     proc_vm_write(1, 0, &ev, 0) != -1)
    fail("ordinary process allowed proc_vm_*");

  int priv_ep = ipc_ep_create();
  int priv_r = (priv_ep >= 0) ? ipc_cap_mint(priv_ep, CAP_R, 0) : -1;
  if(priv_ep < 0 || priv_r < 0)
    fail("failed to create local CAP_R for pm_bind privilege test");
  if(pm_bind(priv_r, PM_NOTIFY_EXIT) != -1)
    fail("ordinary process allowed pm_bind()");
  ipc_close(priv_r);
  ipc_close(priv_ep);

  // Spoofed VFS_OP_PM_* requests without VFS_BADGE_PM must be rejected by vfsd.
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_PM_EXEC_OPEN;
  req.data[0] = 1;
  if(ipc_call(vcap, &req, &resp) != EIPC_OK || resp.status != -1)
    fail("spoofed VFS_OP_PM_EXEC_OPEN was not rejected");

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_PM_EXIT;
  req.data[0] = 1;
  if(ipc_call(vcap, &req, &resp) != EIPC_OK || resp.status != -1)
    fail("spoofed VFS_OP_PM_EXIT was not rejected");

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = VFS_OP_PM_FORK;
  req.data[0] = 1;
  req.data[1] = getpid();
  if(ipc_call(vcap, &req, &resp) != EIPC_OK || resp.status != -1)
    fail("spoofed VFS_OP_PM_FORK was not rejected");
  if(ipc_notify(vcap, VFS_NOTIFY_CONSOLE_DOWN) != EIPC_PERM)
    fail("ordinary process allowed ipc_notify() on CAP_W-only CAP_NAME_VFSD");

  // Verify unknown/removed opcodes on procd and srvd are rejected cleanly.
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = 99;
  if(ipc_call(pcap, &req, &resp) != EIPC_OK || resp.status != EIPC_INVAL)
    fail("unknown PM opcode was not rejected with EIPC_INVAL");
  if(ipc_call(scap, &req, &resp) != EIPC_OK || resp.status != EIPC_INVAL)
    fail("unknown SRV opcode was not rejected with EIPC_INVAL");
  if(ipc_notify(scap, 1ULL) != EIPC_PERM)
    fail("ordinary process allowed ipc_notify() on CAP_W-only CAP_NAME_SRVD");

  // Verify SRV_OP_FINDPID / SRV_OP_LIST (init) and PM_OP_PROCLIST (procd) separation:
  if(findsrvpid(0) != -1 || findsrvpid("") != -1 ||
     findsrvpid("no_such_svc") != -1 || findsrvpid("fdtest") != -1)
    fail("findsrvpid() accepted invalid, missing, or user process name");
  if(srvlist(0, -1) != -1 || srvlist(0, 4) != -1)
    fail("srvlist() accepted invalid NULL/negative arguments");
  if(proclist(0, -1) != -1 || proclist(0, 4) != -1)
    fail("proclist() accepted invalid NULL/negative arguments");

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = PM_OP_PROCLIST;
  req.data[0] = 2;
  struct pm_proc_info tiny_info;
  struct ipc_grant bad_g;
  bad_g.va = (uint64)&tiny_info;
  bad_g.len = sizeof(tiny_info); // smaller than 2 * sizeof(pm_proc_info)
  bad_g.flags = IPC_GRANT_W;
  if(ipc_call_grant(pcap, &req, &resp, &bad_g, 1) != EIPC_OK || resp.status != -1)
    fail("PM_OP_PROCLIST accepted undersized grant buffer");

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = SRV_OP_LIST;
  req.data[0] = 2;
  if(ipc_call_grant(scap, &req, &resp, &bad_g, 1) != EIPC_OK || resp.status != -1)
    fail("SRV_OP_LIST accepted undersized grant buffer");

  static const struct {
    const char *name;
    int         tier;
    int         ppid;
  } expected_svcs[] = {
    { "init",         0,   0 },
    { "procd",        105, 1 },
    { "vfsd",         110, 1 },
    { "consoled",     120, 1 },
    { "xv6fsd",       120, 1 },
    { "ext2d",        120, 1 },
    { "fat32d",       120, 1 },
    { "uartd",        130, 1 },
    { "virtio_diskd", 130, 1 },
    { "timerd",       135, 1 },
  };

  int svc_cnt = srvlist(0, 0);
  if(svc_cnt != 10)
    fail("srvlist(0, 0) did not return all 10 resident system tasks");

  static struct pm_proc_info slist[NPROC];
  int nslist = srvlist(slist, NPROC);
  if(nslist != 10)
    fail("srvlist(slist, NPROC) did not return 10 entries");

  uint svc_seen_mask = 0;
  for(int i = 0; i < nslist; i++){
    if(i > 0 && slist[i - 1].pid >= slist[i].pid)
      fail("srvlist() output not strictly sorted by ascending PID");
    if((slist[i].flags & PM_INFO_SVC) == 0 || slist[i].state != PM_STATE_LIVE)
      fail("srvlist() entry missing PM_INFO_SVC or PM_STATE_LIVE");
    for(uint s = 0; s < sizeof(expected_svcs) / sizeof(expected_svcs[0]); s++){
      if(strcmp(slist[i].name, expected_svcs[s].name) == 0){
        if(slist[i].tier != expected_svcs[s].tier ||
           slist[i].ppid != expected_svcs[s].ppid ||
           slist[i].pid != findsrvpid(expected_svcs[s].name))
          fail("service directory entry in srvlist() mismatch");
        svc_seen_mask |= (1U << s);
      }
    }
  }
  if(svc_seen_mask != ((1U << 10) - 1U))
    fail("srvlist() missing expected resident services");

  // Spawn a tiered child that exits into PM_STATE_ZOMBIE before wait(), so
  // proclist() verifies pure POSIX user processes (zero service entries!).
  int zchild = proc_fork_cfg(0, 37, 0, 0);
  if(zchild < 0)
    fail("proc_fork_cfg for proclist zombie check failed");
  if(zchild == 0)
    exit(0);

  static struct pm_proc_info plist[NPROC];
  int nlist = 0;
  for(int tries = 0; tries < 50; tries++){
    nlist = proclist(plist, NPROC);
    int zready = 0;
    for(int i = 0; i < nlist; i++){
      if(plist[i].pid == zchild && plist[i].state == PM_STATE_ZOMBIE){
        zready = 1;
        break;
      }
    }
    if(zready)
      break;
    pause(1);
  }
  if(nlist < 2)
    fail("proclist(plist, NPROC) missing expected user tasks");

  int saw_self = 0, saw_zchild = 0;
  for(int i = 0; i < nlist; i++){
    if(i > 0 && plist[i - 1].pid >= plist[i].pid)
      fail("proclist() output not strictly sorted by ascending PID");
    if((plist[i].flags & PM_INFO_SVC) != 0 || plist[i].pid == 1)
      fail("proclist() leaked supervisor/service entry into POSIX user table");

    if(plist[i].pid == getpid()){
      if(plist[i].state != PM_STATE_LIVE)
        fail("self entry in proclist() has wrong state");
      saw_self = 1;
    }
    if(plist[i].pid == zchild){
      if(plist[i].ppid != getpid() ||
         plist[i].tier != 37 ||
         plist[i].state != PM_STATE_ZOMBIE)
        fail("zombie child entry in proclist() mismatch");
      saw_zchild = 1;
    }
  }
  if(!saw_self || !saw_zchild)
    fail("proclist() missing self or zombie child");

  int zst = -1;
  if(wait(&zst) != zchild || zst != 0)
    fail("wait for proclist zombie child failed");
  nlist = proclist(plist, NPROC);
  for(int i = 0; i < nlist; i++){
    if(plist[i].pid == zchild)
      fail("reaped zombie child still present in proclist()");
  }

  // Anti-hijack check: a live POSIX user process exec'ing a binary named "ext2d"
  // appears in proclist() as a user process, but MUST NEVER hijack findsrvpid("ext2d")!
  int real_ext2_pid = findsrvpid("ext2d");
  if(real_ext2_pid <= 1)
    fail("findsrvpid(ext2d) failed before anti-hijack check");
  unlink("/ext2d");
  if(link("/cat", "/ext2d") != 0)
    fail("link /cat to /ext2d failed");
  int imp_in[2], imp_out[2];
  if(pipe(imp_in) != 0 || pipe(imp_out) != 0){
    unlink("/ext2d");
    fail("pipe for ext2d anti-hijack check failed");
  }
  int imp_pid = fork();
  if(imp_pid < 0){
    unlink("/ext2d");
    fail("fork for ext2d anti-hijack check failed");
  }
  if(imp_pid == 0){
    close(imp_in[1]);
    close(imp_out[0]);
    close(0);
    if(dup(imp_in[0]) != 0)
      exit(2);
    close(imp_in[0]);
    close(1);
    if(dup(imp_out[1]) != 1)
      exit(3);
    close(imp_out[1]);
    char *imp_argv[] = { "ext2d", 0 };
    exec("/ext2d", imp_argv);
    exit(4);
  }
  close(imp_in[0]);
  close(imp_out[1]);
  // Wait for /ext2d (hard-linked /cat) to finish exec() before checking proc tables.
  char imp_ch = 'Q', imp_echo = 0;
  if(write(imp_in[1], &imp_ch, 1) != 1 ||
     read(imp_out[0], &imp_echo, 1) != 1 ||
     imp_echo != 'Q'){
    close(imp_in[1]);
    close(imp_out[0]);
    wait(0);
    unlink("/ext2d");
    fail("impostor /ext2d exec handshake failed");
  }
  if(findsrvpid("ext2d") != real_ext2_pid || findsrvpid("ext2d") == imp_pid){
    close(imp_in[1]);
    close(imp_out[0]);
    wait(0);
    unlink("/ext2d");
    fail("user process named ext2d hijacked findsrvpid(ext2d)!");
  }
  int saw_impostor = 0;
  nlist = proclist(plist, NPROC);
  for(int i = 0; i < nlist; i++){
    if(plist[i].pid == imp_pid &&
       strcmp(plist[i].name, "ext2d") == 0 &&
       (plist[i].flags & PM_INFO_SVC) == 0){
      saw_impostor = 1;
      break;
    }
  }
  close(imp_in[1]);
  close(imp_out[0]);
  int imp_st = -1;
  if(wait(&imp_st) != imp_pid || imp_st != 0){
    unlink("/ext2d");
    fail("impostor /ext2d did not exit cleanly");
  }
  unlink("/ext2d");
  if(!saw_impostor)
    fail("impostor user process named ext2d missing from proclist()");

  int ps_pipe[2];
  if(pipe(ps_pipe) < 0)
    fail("pipe for /ps execution check failed");
  int pspid = fork();
  if(pspid < 0)
    fail("fork for /ps execution check failed");
  if(pspid == 0){
    close(ps_pipe[0]);
    close(1);
    if(dup(ps_pipe[1]) != 1)
      exit(2);
    close(ps_pipe[1]);
    char *ps_argv[] = { "ps", "-s", 0 };
    exec("/ps", ps_argv);
    exit(3);
  }
  close(ps_pipe[1]);
  char ps_out[512];
  int ps_len = 0, nr;
  while(ps_len < (int)sizeof(ps_out) - 1 &&
        (nr = read(ps_pipe[0], ps_out + ps_len, (int)sizeof(ps_out) - 1 - ps_len)) > 0)
    ps_len += nr;
  ps_out[ps_len] = '\0';
  close(ps_pipe[0]);
  int ps_st = -1;
  if(wait(&ps_st) != pspid || ps_st != 0 || ps_len < 120)
    fail("/ps -s execution failed");

  int bpid = fork();
  if(bpid < 0)
    fail("fork for /boot exec isolation check failed");
  if(bpid == 0){
    char *bargv[] = { "init", 0 };
    if(exec("/boot/init", bargv) != -1)
      exit(2);
    if(exec("/boot/procd", bargv) != -1)
      exit(3);
    if(exec("/boot/vfsd", bargv) != -1)
      exit(4);
    exit(0);
  }
  int bst = -1;
  if(wait(&bst) != bpid || bst != 0)
    fail("ordinary process bypassed vfsd/procd into /boot namespace");

  // Mid-exec OOM test across point_of_no_return:
  // Sibling holds nearly all physical RAM so a tiny victim child has enough
  // pages to fork and validate /usertests ELF headers, crosses proc_vm_reset(),
  // then hits OOM in proc_vm_alloc() and must be terminated cleanly (xstate == -1)
  // without leaking VFS exec handles or physical pages.
  int rdy[2], rel[2];
  if(pipe(rdy) < 0 || pipe(rel) < 0)
    fail("pipe for mid-exec OOM test failed");

  int hog = fork();
  if(hog < 0)
    fail("fork RAM hog failed");
  if(hog == 0){
    close(rdy[0]);
    close(rel[1]);
    const int steps[] = { 256, 16, 1 };
    for(int si = 0; si < 3; si++){
      int np = steps[si];
      for(;;){
        char *a = sbrk(np * 4096);
        if(a == SBRK_ERROR)
          break;
        for(int p = 0; p < np; p++)
          *(a + (uint64)(p + 1) * 4096 - 1) = 1;
      }
    }
    // Leave 12 pages free: enough to fork victim (~4 pages), leaving <16 pages
    // even after victim's old image is freed—far short of /usertests (~45+ pages).
    sbrk(-12 * 4096);
    char ch = 'R';
    (void)write(rdy[1], &ch, 1);
    (void)read(rel[0], &ch, 1);
    exit(0);
  }
  close(rdy[1]);
  close(rel[0]);
  char sig = 0;
  if(read(rdy[0], &sig, 1) != 1 || sig != 'R')
    fail("RAM hog failed to signal readiness");
  close(rdy[0]);

  int victim = fork();
  if(victim < 0){
    (void)write(rel[1], "X", 1);
    close(rel[1]);
    wait(0);
    fail("fork mid-exec OOM victim failed");
  }
  if(victim == 0){
    close(rel[1]);
    char *uargv[] = { "usertests", 0 };
    exec("/usertests", uargv);
    exit(99);
  }
  int vst = 0;
  if(wait(&vst) != victim || vst != -1){
    (void)write(rel[1], "X", 1);
    close(rel[1]);
    wait(0);
    fail("mid-exec OOM victim did not terminate with xstate == -1");
  }

  (void)write(rel[1], "X", 1);
  close(rel[1]);
  int hst = -1;
  if(wait(&hst) != hog || hst != 0)
    fail("RAM hog did not exit cleanly");

  // Confirm procd + vfsd exec pipeline remains healthy after mid-exec OOM abort.
  int check_pid = fork();
  if(check_pid < 0)
    fail("post-OOM fork failed");
  if(check_pid == 0){
    close(1);
    char *eargv[] = { "echo", "ok", 0 };
    exec("/echo", eargv);
    exit(7);
  }
  int cst = -1;
  if(wait(&cst) != check_pid || cst != 0)
    fail("post-OOM exec /echo failed");

  printf("OK\n");
}

static void
test_heap_base_and_stack_guard(void)
{
  printf("[6b] heap_base sbrk floor & unmapped stack guard page... ");

  char *hb = sbrk(0);
  volatile uint64 stack_word = 0x55aa1234deadbeefULL;

  // 1. Negative sbrk below initial sbrk(0) (heap_base) must fail with SBRK_ERROR
  //    without unmapping the live stack or mutating p->sz.
  if(sbrk(-4096) != SBRK_ERROR || sbrklazy(-4096) != SBRK_ERROR ||
     sbrk(-1) != SBRK_ERROR || sbrk(0) != hb)
    fail("negative sbrk below heap_base was not rejected");
  if(stack_word != 0x55aa1234deadbeefULL)
    fail("live stack corrupted after rejected negative sbrk");

  char *g = sbrk(4096);
  if(g != hb || sbrk(0) != hb + 4096)
    fail("sbrk(+4096) from heap_base failed");
  g[0] = 0x7e;
  if(sbrk(-8192) != SBRK_ERROR || sbrk(0) != hb + 4096 || g[0] != 0x7e)
    fail("overshoot sbrk(-8192) across heap_base did not fail atomically");
  if(sbrk(-4096) != hb + 4096 || sbrk(0) != hb || sbrk(-1) != SBRK_ERROR)
    fail("sbrk(-4096) back to exact heap_base failed");

  // 2. Unmapped stack guard page [hb - (USERSTACK + 1)*4096, hb - USERSTACK*4096)
  //    has PTE_V == 0 below heap_base: grant copy and direct writes must fail/fault
  //    rather than lazy-allocating a writable zero page.
  char *guard_va = hb - (uint64)(USERSTACK + 1) * 4096;

  int pfd[2];
  if(pipe(pfd) != 0)
    fail("pipe for guard copy check failed");
  if(write(pfd[1], "G", 1) != 1)
    fail("pipe write for guard copy check failed");
  if(read(pfd[0], guard_va, 1) >= 0)
    fail("read() into unmapped stack guard page unexpectedly succeeded");
  close(pfd[0]);
  close(pfd[1]);

  int gpid = fork();
  if(gpid < 0)
    fail("fork for stack guard write check failed");
  if(gpid == 0){
    *(volatile char *)guard_va = 0x42;
    exit(0);
  }
  int gst = 0;
  if(wait(&gst) != gpid || gst != -1)
    fail("store to unmapped stack guard page did not fault/kill child");

  printf("OK\n");
}

// ---- Async VFS Concurrency & Shared-FD Serialization ----

static uchar fd_async_wbuf[20480];
static uchar fd_async_rbuf[20480];

static void
async_fill_pattern(uchar *buf, int len, uchar seed)
{
  for(int i = 0; i < len; i++)
    buf[i] = (uchar)((seed * 37 + (i * 13) + (i >> 5)) & 0xff);
}

static int
async_rw_worker(const char *path, uchar seed, int total_len)
{
  async_fill_pattern(fd_async_wbuf, total_len, seed);
  int fd = open(path, O_CREATE | O_RDWR | O_TRUNC);
  if(fd < 0)
    return 10;
  if(write(fd, fd_async_wbuf, total_len) != total_len){
    close(fd);
    return 11;
  }
  struct stat st;
  if(fstat(fd, &st) != 0 || st.size != (uint64)total_len){
    close(fd);
    return 12;
  }
  close(fd);

  fd = open(path, O_RDONLY);
  if(fd < 0)
    return 13;
  int got = 0;
  while(got < total_len){
    int r = read(fd, fd_async_rbuf + got, total_len - got);
    if(r <= 0){
      close(fd);
      return 14;
    }
    got += r;
  }
  close(fd);
  if(memcmp(fd_async_rbuf, fd_async_wbuf, (uint)total_len) != 0)
    return 15;
  return 0;
}

static void
test_async_vfs_concurrency(void)
{
  printf("[7/7] async VFS concurrency, non-blocking fsck/mount & shared-FD order... ");

  mkdir("/fd_m_ext2");
  mkdir("/fd_m_fat32");
  if(mount("ext2", "/fd_m_ext2", 2) != 0)
    fail("async mount ext2 failed");
  if(mount("fat32", "/fd_m_fat32", 3) != 0)
    fail("async mount fat32 failed");

  // 1. Six concurrent multi-chunk (> STAGE_SZ) workers spanning xv6fs, ext2, and fat32
  //    while parent concurrently exercises pipes and fork/exit hooks.
  const char *paths[6] = {
    "/fd_a0", "/fd_a1",
    "/fd_m_ext2/a2", "/fd_m_ext2/a3",
    "/fd_m_fat32/a4", "/fd_m_fat32/a5",
  };
  int wpids[6];
  for(int i = 0; i < 6; i++){
    wpids[i] = fork();
    if(wpids[i] < 0)
      fail("async worker fork failed");
    if(wpids[i] == 0)
      exit(async_rw_worker(paths[i], (uchar)(i + 1), 20480));
  }

  // Concurrent pipe traffic + short fork/exit churn while all 3 FS backends are busy
  int p[2];
  if(pipe(p) != 0)
    fail("async concurrent pipe failed");
  for(int round = 0; round < 8; round++){
    uchar tok = (uchar)(0x40 + round), rx = 0;
    if(write(p[1], &tok, 1) != 1 || read(p[0], &rx, 1) != 1 || rx != tok)
      fail("async concurrent pipe round-trip mismatch");
  }
  close(p[0]);
  close(p[1]);

  for(int i = 0; i < 6; i++){
    int st = -1;
    if(wait(&st) <= 0 || st != 0)
      fail("async multi-backend worker failed");
  }
  for(int i = 0; i < 6; i++)
    unlink(paths[i]);

  // 2. Shared-FD atomic multi-chunk writes across 4 forked children (4 * 20480 = 81920 bytes).
  int sfd = open("/fd_m_ext2/shared_async", O_CREATE | O_RDWR | O_TRUNC);
  if(sfd < 0)
    fail("shared_async open failed");
  for(int c = 0; c < 4; c++){
    int pid = fork();
    if(pid < 0)
      fail("shared_async fork failed");
    if(pid == 0){
      memset(fd_async_wbuf, 0x61 + c, 20480);
      if(write(sfd, fd_async_wbuf, 20480) != 20480)
        exit(1);
      exit(0);
    }
  }
  for(int c = 0; c < 4; c++){
    int st = -1;
    if(wait(&st) <= 0 || st != 0)
      fail("shared_async child write failed");
  }
  struct stat sst;
  if(fstat(sfd, &sst) != 0 || sst.size != 81920)
    fail("shared_async fstat size != 81920");
  close(sfd);

  // Verify each 20480-byte slice is homogeneous (no mid-write chunk interleaving!)
  sfd = open("/fd_m_ext2/shared_async", O_RDONLY);
  if(sfd < 0)
    fail("shared_async reopen failed");
  int seen_mask = 0;
  int verified_bytes = 0;
  for(int slice = 0; slice < 4; slice++){
    int got = 0;
    while(got < 20480){
      int r = read(sfd, fd_async_rbuf + got, 20480 - got);
      if(r <= 0)
        fail("shared_async readback failed");
      got += r;
    }
    uchar ch = fd_async_rbuf[0];
    if(ch < 0x61 || ch > 0x64)
      fail("shared_async unexpected slice byte");
    for(int b = 0; b < 20480; b++){
      if(fd_async_rbuf[b] != ch)
        fail("shared_async multi-chunk write interleaved!");
    }
    seen_mask |= (1 << (ch - 0x61));
    verified_bytes += got;
  }
  close(sfd);
  if(seen_mask != 0x0f || verified_bytes != 81920)
    fail("shared_async missing child slice");
  unlink("/fd_m_ext2/shared_async");

  // 3. Kill child mid-async-write on ext2, reap it, and immediately umount ext2
  //    (verifies draining-aborted-async retry in vfs_umount_prepare!).
  int kpid = fork();
  if(kpid < 0)
    fail("kill-mid-write fork failed");
  if(kpid == 0){
    int kfd = open("/fd_m_ext2/killme", O_CREATE | O_RDWR | O_TRUNC);
    if(kfd < 0)
      exit(1);
    memset(fd_async_wbuf, 0x55, 20480);
    for(int r = 0; r < 64; r++)
      (void)write(kfd, fd_async_wbuf, 20480);
    close(kfd);
    exit(0);
  }
  pause(1);
  kill(kpid);
  int kst = -1;
  if(wait(&kst) != kpid)
    fail("wait kill-mid-write child failed");
  if(umount("/fd_m_ext2") != 0)
    fail("immediate umount after killing async writer failed");

  // 4. Offline async fsck("ext2", 2) concurrently with active fat32 I/O + root I/O + pipes!
  int fpid = fork();
  if(fpid < 0)
    fail("concurrent fsck fork failed");
  if(fpid == 0){
    int rc = fsck("ext2", 2);
    exit((rc >= 0) ? 0 : 1);
  }
  int mpid = fork();
  if(mpid < 0)
    fail("concurrent fat32 worker fork failed");
  if(mpid == 0)
    exit(async_rw_worker("/fd_m_fat32/during_fsck", 0x99, 12288));

  // Root xv6fs I/O while ext2 fsck and fat32 I/O are in flight
  if(async_rw_worker("/fd_fsck_root", 0x77, 8192) != 0)
    fail("root xv6fs I/O failed during concurrent ext2 fsck");
  unlink("/fd_fsck_root");

  for(int k = 0; k < 2; k++){
    int st = -1;
    if(wait(&st) <= 0 || st != 0)
      fail("concurrent fsck or fat32 worker failed");
  }
  unlink("/fd_m_fat32/during_fsck");

  // Remount ext2 cleanly to clean up killme and verify filesystem health
  if(mount("ext2", "/fd_m_ext2", 2) != 0)
    fail("post-fsck remount ext2 failed");
  unlink("/fd_m_ext2/killme");
  if(umount("/fd_m_ext2") != 0)
    fail("final umount ext2 failed");
  if(umount("/fd_m_fat32") != 0)
    fail("final umount fat32 failed");
  unlink("/fd_m_ext2");
  unlink("/fd_m_fat32");

  printf("OK\n");
  printf("fdtest: ASYNC_VFS_CONCURRENCY_OK=%d\n", verified_bytes);
}

// ---- Dynamic Page-Pooled vfiles & Pipes ----

#define DYN_POOL_FILES     8
#define DYN_POOL_FILE_LEN  128
#define DYN_POOL_WORKERS   18
#define DYN_WORKER_PIPES   5
#define DYN_WORKER_FILES   4
#define DYN_PIPE_TOK_LEN   24

static void
dyn_pool_file_name(int idx, char *out)
{
  // "/fd_dp_X"
  out[0] = '/';
  out[1] = 'f';
  out[2] = 'd';
  out[3] = '_';
  out[4] = 'd';
  out[5] = 'p';
  out[6] = '_';
  out[7] = (char)('0' + idx);
  out[8] = '\0';
}

static uchar
dyn_pool_file_byte(int fidx, int pos)
{
  return (uchar)((fidx * 53 + pos * 17 + 0x29) & 0xff);
}

static uchar
dyn_pool_pipe_byte(int w, int k, int j)
{
  return (uchar)((w * 97 + k * 31 + j * 13 + 0x5a) & 0xff);
}

// Measure exact system-wide free 4 KiB pages in a short-lived child without
// allocating any FD or pipe in vfsd during measurement.
static int
count_free_pages_vfs(int check_oom_reserves)
{
  int pid = fork();
  if(pid < 0)
    fail("count_free_pages_vfs fork failed");
  if(pid == 0){
    int n = 0;
    uint64 sz0 = (uint64)sbrk(0);
    const int steps[3] = { 256, 16, 1 };
    for(int si = 0; si < 3; si++){
      int np = steps[si];
      for(;;){
        char *a = sbrk(np * 4096);
        if(a == SBRK_ERROR)
          break;
        n += np;
      }
    }

    if(check_oom_reserves){
      // At 0 free physical pages, NPIPE_STATIC (4) and NFILE_STATIC (32)
      // static OOM reserves in vfsd must still serve pipe() + I/O cleanly,
      // and exhausting dynamic pipe growth must fail cleanly with -1.
      int held[6][2];
      int nheld = 0;
      for(int i = 0; i < 6; i++){
        if(pipe(held[i]) < 0)
          break;
        uchar tx = (uchar)(0xa0 + i), rx = 0;
        if(write(held[i][1], &tx, 1) != 1 ||
           read(held[i][0], &rx, 1) != 1 ||
           rx != tx)
          exit(-11);
        nheld++;
      }
      for(int i = 0; i < nheld; i++){
        close(held[i][0]);
        close(held[i][1]);
      }
      if(nheld < 2 || nheld >= 6)
        exit(-12);
    }

    if(sbrk(-((int)((uint64)sbrk(0) - sz0))) == SBRK_ERROR)
      exit(-13);
    exit(n);
  }

  int st = -1;
  if(wait(&st) != pid || st <= 0)
    fail("count_free_pages_vfs child failed");
  return st;
}

static void
test_dynamic_vfile_and_pipe_pools(void)
{
  printf("[8/8] dynamic page-pooled vfiles (>200) & pipes (>80) + page reclaim... ");

  for(int f = 0; f < DYN_POOL_FILES; f++){
    char path[16];
    uchar fbuf[DYN_POOL_FILE_LEN];
    dyn_pool_file_name(f, path);
    unlink(path);
    for(int b = 0; b < DYN_POOL_FILE_LEN; b++)
      fbuf[b] = dyn_pool_file_byte(f, b);
    int fd = open(path, O_CREATE | O_RDWR | O_TRUNC);
    if(fd < 0 || write(fd, fbuf, DYN_POOL_FILE_LEN) != DYN_POOL_FILE_LEN)
      fail("setup dynamic pool test file failed");
    close(fd);
    // Warm read path so bcache/dcache are steady before baseline free0 snapshot.
    fd = open(path, O_RDONLY);
    if(fd < 0 || read(fd, fbuf, DYN_POOL_FILE_LEN) != DYN_POOL_FILE_LEN)
      fail("warm read dynamic pool test file failed");
    close(fd);
  }

  (void)count_free_pages_vfs(1);
  int free0 = count_free_pages_vfs(0);

  // Phase A: 18 concurrent worker processes simultaneously holding:
  //   - 18 * 5 + 2 + 1 = 93 concurrent live pipes (> 80, exceeding old NPIPE=64)
  //   - 18 * (5*2 + 4) + 4 + 3 = 259 distinct vfiles (> 200, exceeding old NFILE=100)
  int ready_p[2], rel_p[2];
  if(pipe(ready_p) != 0 || pipe(rel_p) != 0)
    fail("dynamic pool barrier pipe failed");

  for(int w = 0; w < DYN_POOL_WORKERS; w++){
    int pid = fork();
    if(pid < 0)
      fail("dynamic pool worker fork failed");
    if(pid == 0){
      close(ready_p[0]);
      close(rel_p[1]);
      // Pack barrier FDs into 0..1 to fit 5 pipes (10 FDs) + 4 files within NOFILE=16.
      close(0);
      close(1);
      close(2);
      int rdy_w = dup(ready_p[1]);
      int go_r = dup(rel_p[0]);
      close(ready_p[1]);
      close(rel_p[0]);
      if(rdy_w != 0 || go_r != 1)
        exit(20);

      int pfd[DYN_WORKER_PIPES][2];
      for(int k = 0; k < DYN_WORKER_PIPES; k++){
        if(pipe(pfd[k]) != 0)
          exit(30 + k);
        uchar tok[DYN_PIPE_TOK_LEN];
        for(int j = 0; j < DYN_PIPE_TOK_LEN; j++)
          tok[j] = dyn_pool_pipe_byte(w, k, j);
        if(write(pfd[k][1], tok, DYN_PIPE_TOK_LEN) != DYN_PIPE_TOK_LEN)
          exit(40 + k);
      }

      int ffd[DYN_WORKER_FILES];
      for(int f = 0; f < DYN_WORKER_FILES; f++){
        int fidx = (w + f) & (DYN_POOL_FILES - 1);
        char path[16];
        dyn_pool_file_name(fidx, path);
        ffd[f] = open(path, O_RDONLY);
        if(ffd[f] < 0)
          exit(50 + f);
        int pre_off = (w * 3 + f * 7) % 40;
        if(pre_off > 0){
          uchar pre[40];
          if(read(ffd[f], pre, pre_off) != pre_off)
            exit(60 + f);
          for(int b = 0; b < pre_off; b++){
            if(pre[b] != dyn_pool_file_byte(fidx, b))
              exit(65 + f);
          }
        }
      }

      uchar tag = (uchar)(0x80 + w);
      if(write(rdy_w, &tag, 1) != 1)
        exit(70);

      uchar gate = 0;
      if(read(go_r, &gate, 1) != 0)
        exit(71);

      // Verify all 5 pipes per worker (90 distinct pipes across workers)
      for(int k = 0; k < DYN_WORKER_PIPES; k++){
        if(close(pfd[k][1]) != 0)
          exit(75 + k);
        uchar rx[DYN_PIPE_TOK_LEN + 4];
        int got = read(pfd[k][0], rx, DYN_PIPE_TOK_LEN);
        if(got != DYN_PIPE_TOK_LEN)
          exit(80 + k);
        for(int j = 0; j < DYN_PIPE_TOK_LEN; j++){
          if(rx[j] != dyn_pool_pipe_byte(w, k, j))
            exit(85 + k);
        }
        if(read(pfd[k][0], rx, 1) != 0 || close(pfd[k][0]) != 0)
          exit(90 + k);
      }

      // Verify all 4 independent open file descriptions per worker (72 file vfiles)
      for(int f = 0; f < DYN_WORKER_FILES; f++){
        int fidx = (w + f) & (DYN_POOL_FILES - 1);
        int pre_off = (w * 3 + f * 7) % 40;
        uchar fchk[32];
        if(read(ffd[f], fchk, sizeof(fchk)) != (int)sizeof(fchk))
          exit(95 + f);
        for(int b = 0; b < (int)sizeof(fchk); b++){
          if(fchk[b] != dyn_pool_file_byte(fidx, pre_off + b))
            exit(100 + f);
        }
        if(close(ffd[f]) != 0)
          exit(105 + f);
      }

      close(rdy_w);
      close(go_r);
      exit(0);
    }
  }

  close(ready_p[1]);
  close(rel_p[0]);

  uint worker_mask = 0;
  for(int w = 0; w < DYN_POOL_WORKERS; w++){
    uchar tag = 0;
    if(read(ready_p[0], &tag, 1) != 1 ||
       tag < 0x80 || tag >= (uchar)(0x80 + DYN_POOL_WORKERS))
      fail("dynamic pool worker readiness handshake failed");
    uint bit = 1U << (tag - 0x80);
    if(worker_mask & bit)
      fail("duplicate dynamic pool worker readiness tag");
    worker_mask |= bit;
  }
  if(worker_mask != ((1U << DYN_POOL_WORKERS) - 1U))
    fail("incomplete dynamic pool worker mask");

  // At peak occupancy (92 live pipes, >256 live vfiles), exercise one more pipe
  // (93rd live pipe) and one more file open (>259th live vfile) in the parent!
  int peak_p[2];
  if(pipe(peak_p) != 0)
    fail("93rd concurrent pipe at peak load failed");
  const char *peak_msg = "PEAK_PIPE_93_OK!";
  char peak_rx[20];
  memset(peak_rx, 0, sizeof(peak_rx));
  if(write(peak_p[1], peak_msg, 16) != 16 ||
     read(peak_p[0], peak_rx, 16) != 16 ||
     strcmp(peak_rx, peak_msg) != 0)
    fail("93rd concurrent pipe I/O mismatch");
  close(peak_p[0]);
  close(peak_p[1]);

  char p0_path[16];
  dyn_pool_file_name(0, p0_path);
  int peak_fd = open(p0_path, O_RDONLY);
  if(peak_fd < 0)
    fail("open >259th concurrent vfile at peak load failed");
  uchar p0_chk[16];
  if(read(peak_fd, p0_chk, sizeof(p0_chk)) != (int)sizeof(p0_chk))
    fail("read >259th concurrent vfile at peak load failed");
  for(int b = 0; b < (int)sizeof(p0_chk); b++){
    if(p0_chk[b] != dyn_pool_file_byte(0, b))
      fail("data mismatch on >259th concurrent vfile");
  }
  close(peak_fd);

  // Release all 18 workers to verify & close all 90 worker pipes + 72 file FDs.
  close(rel_p[1]);
  for(int w = 0; w < DYN_POOL_WORKERS; w++){
    int st = -1;
    if(wait(&st) <= 0 || st != 0)
      fail("dynamic pool worker verification/close failed");
  }
  close(ready_p[0]);

  // Phase B: Out-of-order interleaved upage_free() coalescing test:
  //   1. First allocate 6 pipes (allocating lower-address dynamic pipe pages).
  //   2. Next open 36 distinct file FDs across 3 children (allocating a higher-
  //      address dynamic vfile_pool chunk page above the pipe pages).
  //   3. Close all 6 pipes FIRST (inserting interior free pages below brk),
  //      then release the 3 file-holding children so upage_free() coalesces
  //      both the top vfile chunk page and the interior freed pipe pages!
  int p_rdy[2], p_rel[2], f_rdy[2], f_rel[2];
  if(pipe(p_rdy) != 0 || pipe(p_rel) != 0 ||
     pipe(f_rdy) != 0 || pipe(f_rel) != 0)
    fail("interleaved coalescing sync pipes failed");

  int p_holder = fork();
  if(p_holder < 0)
    fail("fork p_holder failed");
  if(p_holder == 0){
    close(p_rdy[0]); close(p_rel[1]);
    close(f_rdy[0]); close(f_rdy[1]); close(f_rel[0]); close(f_rel[1]);
    close(0); close(1); close(2);
    int rw = dup(p_rdy[1]);
    int gr = dup(p_rel[0]);
    close(p_rdy[1]); close(p_rel[0]);
    int hp[6][2];
    for(int i = 0; i < 6; i++){
      if(pipe(hp[i]) != 0)
        exit(10 + i);
      uchar v = (uchar)(0x33 + i);
      if(write(hp[i][1], &v, 1) != 1)
        exit(20 + i);
    }
    (void)write(rw, "P", 1);
    char ch = 0;
    (void)read(gr, &ch, 1);
    for(int i = 0; i < 6; i++){
      uchar v = 0;
      if(read(hp[i][0], &v, 1) != 1 || v != (uchar)(0x33 + i))
        exit(30 + i);
      close(hp[i][0]);
      close(hp[i][1]);
    }
    close(rw); close(gr);
    exit(0);
  }
  close(p_rdy[1]);
  close(p_rel[0]);
  char p_ack = 0;
  if(read(p_rdy[0], &p_ack, 1) != 1 || p_ack != 'P')
    fail("p_holder readiness failed");
  close(p_rdy[0]);

  for(int c = 0; c < 3; c++){
    int fp = fork();
    if(fp < 0)
      fail("fork file holder failed");
    if(fp == 0){
      close(p_rel[1]);
      close(f_rdy[0]); close(f_rel[1]);
      close(0); close(1); close(2);
      int rw = dup(f_rdy[1]);
      int gr = dup(f_rel[0]);
      close(f_rdy[1]); close(f_rel[0]);
      int hf[12];
      for(int i = 0; i < 12; i++){
        char path[16];
        dyn_pool_file_name(i & (DYN_POOL_FILES - 1), path);
        hf[i] = open(path, O_RDONLY);
        if(hf[i] < 0)
          exit(10 + i);
      }
      (void)write(rw, "F", 1);
      char ch = 0;
      (void)read(gr, &ch, 1);
      for(int i = 0; i < 12; i++){
        uchar b0 = 0;
        if(read(hf[i], &b0, 1) != 1 ||
           b0 != dyn_pool_file_byte(i & (DYN_POOL_FILES - 1), 0))
          exit(30 + i);
        close(hf[i]);
      }
      close(rw); close(gr);
      exit(0);
    }
  }
  close(f_rdy[1]);
  close(f_rel[0]);
  for(int c = 0; c < 3; c++){
    char f_ack = 0;
    if(read(f_rdy[0], &f_ack, 1) != 1 || f_ack != 'F')
      fail("file holder readiness failed");
  }
  close(f_rdy[0]);

  // Free lower-address pipe pages first while higher-address vfile page stays pinned!
  close(p_rel[1]);
  int pst = -1;
  if(wait(&pst) != p_holder || pst != 0)
    fail("p_holder exit failed");

  // Now release the 3 file holders so vfile_pool frees the top chunk page and
  // upage_free() coalesces all interior freed pipe pages back to the kernel!
  close(f_rel[1]);
  for(int c = 0; c < 3; c++){
    int fst = -1;
    if(wait(&fst) <= 0 || fst != 0)
      fail("file holder exit failed");
  }

  int free1 = count_free_pages_vfs(0);

  for(int f = 0; f < DYN_POOL_FILES; f++){
    char path[16];
    dyn_pool_file_name(f, path);
    unlink(path);
  }

  if(free1 != free0){
    printf("free0=%d free1=%d ", free0, free1);
    fail("vfsd leaked dynamic physical pages across vfile/pipe pool burst");
  }

  printf("OK (vfiles=260 pipes=93 free=%d)\n", free1);
}

// ---- POSIX ETXTBSY Mutual Exclusion ----

static void
copy_file_exact(const char *src, const char *dst)
{
  unlink(dst);
  int sfd = open(src, O_RDONLY);
  if(sfd < 0)
    fail("copy_file_exact open src failed");
  int dfd = open(dst, O_CREATE | O_WRONLY | O_TRUNC);
  if(dfd < 0){
    close(sfd);
    fail("copy_file_exact open dst failed");
  }
  static uchar cbuf[4096];
  int n;
  while((n = read(sfd, cbuf, sizeof(cbuf))) > 0){
    if(write(dfd, cbuf, n) != n){
      close(sfd);
      close(dfd);
      fail("copy_file_exact write failed");
    }
  }
  close(sfd);
  close(dfd);
  if(n < 0)
    fail("copy_file_exact read failed");
}

// Extend trailing PT_LOAD so cold-cache streaming exec() widens the ETXTBSY window.
static uint64
build_padded_echo_elf(const char *dst, uint64 extra_bytes)
{
  unlink(dst);
  int sfd = open("/echo", O_RDONLY);
  if(sfd < 0)
    fail("open /echo for padded ELF failed");

  static uchar hbuf[4096];
  int got0 = read(sfd, hbuf, sizeof(hbuf));
  if(got0 < (int)sizeof(struct elfhdr)){
    close(sfd);
    fail("short read on /echo ELF header");
  }

  struct elfhdr eh;
  memmove(&eh, hbuf, sizeof(eh));
  if(eh.magic != ELF_MAGIC ||
     eh.phentsize != sizeof(struct proghdr) ||
     eh.phnum == 0 || eh.phnum > 16 ||
     eh.phoff + (uint64)eh.phnum * sizeof(struct proghdr) > (uint64)got0){
    close(sfd);
    fail("unexpected /echo ELF program header layout");
  }

  int last_idx = -1;
  uint64 max_load_end = eh.phoff + (uint64)eh.phnum * sizeof(struct proghdr);
  struct proghdr last_ph;
  memset(&last_ph, 0, sizeof(last_ph));
  for(int i = 0; i < (int)eh.phnum; i++){
    struct proghdr ph;
    memmove(&ph, hbuf + eh.phoff + (uint64)i * sizeof(struct proghdr), sizeof(ph));
    if(ph.type != ELF_PROG_LOAD)
      continue;
    if(ph.off + ph.filesz > max_load_end)
      max_load_end = ph.off + ph.filesz;
    if(last_idx < 0 || ph.vaddr >= last_ph.vaddr){
      last_idx = i;
      last_ph = ph;
    }
  }
  if(last_idx < 0 || last_ph.off + last_ph.filesz < max_load_end){
    close(sfd);
    fail("could not locate trailing PT_LOAD segment in /echo");
  }

  uint64 orig_end = last_ph.off + last_ph.filesz;
  uint64 new_seg_sz = ((last_ph.memsz + 4095ULL) & ~4095ULL) + extra_bytes;
  last_ph.filesz = new_seg_sz;
  last_ph.memsz = new_seg_sz;
  memmove(hbuf + eh.phoff + (uint64)last_idx * sizeof(struct proghdr),
          &last_ph, sizeof(last_ph));

  int dfd = open(dst, O_CREATE | O_WRONLY | O_TRUNC);
  if(dfd < 0){
    close(sfd);
    fail("open padded ELF dst failed");
  }

  uint64 written = 0;
  uint64 first_n = ((uint64)got0 < orig_end) ? (uint64)got0 : orig_end;
  if(write(dfd, hbuf, (int)first_n) != (int)first_n){
    close(sfd);
    close(dfd);
    fail("write padded ELF header chunk failed");
  }
  written += first_n;

  while(written < orig_end){
    uint64 rem = orig_end - written;
    int ask = (rem > sizeof(hbuf)) ? (int)sizeof(hbuf) : (int)rem;
    int r = read(sfd, hbuf, ask);
    if(r <= 0 || write(dfd, hbuf, r) != r){
      close(sfd);
      close(dfd);
      fail("copy padded ELF body failed");
    }
    written += (uint64)r;
  }
  close(sfd);

  uint64 target_sz = last_ph.off + new_seg_sz;
  memset(hbuf, 0, sizeof(hbuf));
  while(written < target_sz){
    uint64 rem = target_sz - written;
    int chunk = (rem > sizeof(hbuf)) ? (int)sizeof(hbuf) : (int)rem;
    if(write(dfd, hbuf, chunk) != chunk){
      close(dfd);
      fail("zero-pad trailing PT_LOAD segment failed");
    }
    written += (uint64)chunk;
  }
  close(dfd);
  return target_sz;
}

static void
expect_exec_fails(const char *path)
{
  int pid = fork();
  if(pid < 0)
    fail("fork for expect_exec_fails failed");
  if(pid == 0){
    char *eargv[] = { "etxt", "BAD", 0 };
    if(exec((char *)path, eargv) != -1)
      exit(2);
    exit(0);
  }
  int st = -1;
  if(wait(&st) != pid || st != 0)
    fail("exec() unexpectedly succeeded while writable FD was open");
}

static void
expect_exec_succeeds(const char *path, const char *tok)
{
  int p[2];
  if(pipe(p) != 0)
    fail("pipe for expect_exec_succeeds failed");
  int pid = fork();
  if(pid < 0)
    fail("fork for expect_exec_succeeds failed");
  if(pid == 0){
    close(p[0]);
    close(1);
    if(dup(p[1]) != 1)
      exit(2);
    close(p[1]);
    char *eargv[] = { "etxt", (char *)tok, 0 };
    exec((char *)path, eargv);
    exit(3);
  }
  close(p[1]);
  char out[64];
  int tot = 0, r;
  while(tot < (int)sizeof(out) - 1 &&
        (r = read(p[0], out + tot, (int)sizeof(out) - 1 - tot)) > 0)
    tot += r;
  out[tot] = '\0';
  close(p[0]);
  int st = -1;
  int tlen = strlen(tok);
  if(wait(&st) != pid || st != 0 ||
     tot != tlen + 1 || memcmp(out, tok, (uint)tlen) != 0 || out[tlen] != '\n')
    fail("expected exec() to succeed and emit exact token");
}

static void
test_etxtbsy_write_exec_exclusion(void)
{
  printf("[9/9] POSIX ETXTBSY mutual exclusion (writable FDs <-> streaming exec)... ");

  // Part 1: Open writable FD (O_WRONLY, O_RDWR, dup, fork-inherited) blocks exec(),
  // while O_RDONLY allows exec() and closing all writable FDs unblocks exec().
  copy_file_exact("/echo", "/fd_etxt_bin");
  unlink("/fd_etxt_bin_ln");
  if(link("/fd_etxt_bin", "/fd_etxt_bin_ln") != 0)
    fail("link /fd_etxt_bin_ln failed");

  int wfd = open("/fd_etxt_bin", O_WRONLY);
  if(wfd < 0)
    fail("open /fd_etxt_bin O_WRONLY failed");
  expect_exec_fails("/fd_etxt_bin");
  expect_exec_fails("/fd_etxt_bin_ln");

  int wdup = dup(wfd);
  if(wdup < 0)
    fail("dup O_WRONLY fd failed");
  close(wfd);
  expect_exec_fails("/fd_etxt_bin");
  close(wdup);

  int rwfd = open("/fd_etxt_bin", O_RDWR);
  if(rwfd < 0)
    fail("open /fd_etxt_bin O_RDWR failed");
  int hrdy[2], hrel[2];
  if(pipe(hrdy) != 0 || pipe(hrel) != 0)
    fail("pipe for inherited O_RDWR holder failed");
  int hpid = fork();
  if(hpid < 0)
    fail("fork inherited O_RDWR holder failed");
  if(hpid == 0){
    close(hrdy[0]);
    close(hrel[1]);
    (void)write(hrdy[1], "H", 1);
    close(hrdy[1]);
    char c = 0;
    (void)read(hrel[0], &c, 1);
    close(hrel[0]);
    exit(0); // exit() without explicit close(rwfd) tests VFS_OP_PM_EXIT write_vfiles release
  }
  close(hrdy[1]);
  close(hrel[0]);
  close(rwfd); // Parent closes its own O_RDWR FD; child still holds inherited vfile!
  char hch = 0;
  if(read(hrdy[0], &hch, 1) != 1 || hch != 'H')
    fail("inherited O_RDWR holder handshake failed");
  close(hrdy[0]);

  expect_exec_fails("/fd_etxt_bin");

  close(hrel[1]);
  int hst = -1;
  if(wait(&hst) != hpid || hst != 0)
    fail("inherited O_RDWR holder exit failed");

  expect_exec_succeeds("/fd_etxt_bin", "ETXT_AFTER_CLOSE_OK");

  int rfd1 = open("/fd_etxt_bin", O_RDONLY);
  int rfd2 = (rfd1 >= 0) ? dup(rfd1) : -1;
  if(rfd1 < 0 || rfd2 < 0)
    fail("open/dup O_RDONLY on /fd_etxt_bin failed");
  expect_exec_succeeds("/fd_etxt_bin", "ETXT_RDONLY_ALLOWED_OK");
  close(rfd1);
  close(rfd2);
  if(unlink("/fd_etxt_bin_ln") != 0 || unlink("/fd_etxt_bin") != 0)
    fail("cleanup /fd_etxt_bin failed");

  // Part 2: Active streaming VFS_OP_PM_EXEC_OPEN session (vn->exec_refs > 0)
  // rejects O_WRONLY, O_RDWR, and O_RDONLY|O_TRUNC without truncating/mutating,
  // while permitting O_RDONLY and POSIX unlink().
  umount("/fd_etxt_m");
  mkdir("/fd_etxt_m");
  if(mount("ext2", "/fd_etxt_m", 2) != 0)
    fail("mount ext2 for ETXTBSY streaming test failed");

  int caught = 0;
  for(int round = 0; round < 6 && !caught; round++){
    unlink("/fd_etxt_m/big_link");
    uint64 orig_sz = build_padded_echo_elf("/fd_etxt_m/big_echo", 256ULL * 1024ULL);
    if(link("/fd_etxt_m/big_echo", "/fd_etxt_m/big_link") != 0)
      fail("link /fd_etxt_m/big_link failed");

    // Unmount + remount flushes ext2d's bcache cold so streaming 256+ KiB of
    // ELF segments issues dozens of VirtIO disk reads while vn->exec_refs > 0.
    if(umount("/fd_etxt_m") != 0 || mount("ext2", "/fd_etxt_m", 2) != 0)
      fail("remount ext2 cold for ETXTBSY streaming test failed");

    int go_p[2], out_p[2];
    if(pipe(go_p) != 0 || pipe(out_p) != 0)
      fail("pipe for ETXTBSY streaming child failed");

    int epid = fork();
    if(epid < 0)
      fail("fork ETXTBSY streaming child failed");
    if(epid == 0){
      close(go_p[0]);
      close(out_p[0]);
      close(1);
      if(dup(out_p[1]) != 1)
        exit(2);
      close(out_p[1]);
      (void)write(go_p[1], "S", 1);
      close(go_p[1]);
      char *eargv[] = { "big_echo", "ETXT_STREAM_OK", 0 };
      for(int k = 0; k < 200; k++)
        exec("/fd_etxt_m/big_echo", eargv);
      exit(3);
    }
    close(go_p[1]);
    close(out_p[1]);
    char sch = 0;
    if(read(go_p[0], &sch, 1) != 1 || sch != 'S')
      fail("ETXTBSY streaming child start handshake failed");
    close(go_p[0]);

    for(int tries = 0; tries < 20000; tries++){
      int pfd = open("/fd_etxt_m/big_echo", O_WRONLY);
      if(pfd >= 0){
        close(pfd);
        continue;
      }

      int rw_try = open("/fd_etxt_m/big_echo", O_RDWR);
      if(rw_try >= 0){
        close(rw_try);
        break; // exec finished right between probes; retry cold round
      }
      int tr_try = open("/fd_etxt_m/big_echo", O_RDONLY | O_TRUNC);
      if(tr_try >= 0){
        close(tr_try);
        break;
      }
      int cr_try = open("/fd_etxt_m/big_echo", O_CREATE | O_WRONLY | O_TRUNC);
      if(cr_try >= 0){
        close(cr_try);
        break;
      }

      int ro_fd = open("/fd_etxt_m/big_echo", O_RDONLY);
      if(ro_fd < 0)
        fail("open(O_RDONLY) rejected during active streaming exec");
      struct stat st;
      uint32 magic = 0;
      if(fstat(ro_fd, &st) != 0 || st.size != orig_sz ||
         read(ro_fd, &magic, sizeof(magic)) != (int)sizeof(magic) ||
         magic != ELF_MAGIC){
        close(ro_fd);
        fail("rejected O_TRUNC/writable open mutated active exec binary");
      }
      close(ro_fd);

      if(unlink("/fd_etxt_m/big_echo") != 0)
        fail("unlink() rejected during active streaming exec");

      // Confirm vn->exec_refs > 0 remained active across every check above!
      int post_wfd = open("/fd_etxt_m/big_link", O_WRONLY);
      if(post_wfd >= 0){
        close(post_wfd);
        break;
      }
      caught = 1;
      break;
    }

    char eout[64];
    int etot = 0, er;
    while(etot < (int)sizeof(eout) - 1 &&
          (er = read(out_p[0], eout + etot, (int)sizeof(eout) - 1 - etot)) > 0)
      etot += er;
    eout[etot] = '\0';
    close(out_p[0]);
    int est = -1;
    if(wait(&est) != epid || est != 0 || strcmp(eout, "ETXT_STREAM_OK\n") != 0)
      fail("streaming exec child did not complete cleanly");

    // Once exec session closes (vn->exec_refs == 0), writable + O_TRUNC open succeeds.
    int after_wfd = open("/fd_etxt_m/big_link", O_RDWR | O_TRUNC);
    if(after_wfd < 0)
      fail("writable open still blocked after streaming exec closed");
    struct stat ast;
    if(fstat(after_wfd, &ast) != 0 || ast.size != 0)
      fail("post-exec O_TRUNC did not truncate to 0");
    close(after_wfd);

    unlink("/fd_etxt_m/big_echo");
    if(unlink("/fd_etxt_m/big_link") != 0)
      fail("unlink /fd_etxt_m/big_link failed");
  }

  if(!caught)
    fail("did not observe mid-stream vn->exec_refs > 0 ETXTBSY window");

  if(umount("/fd_etxt_m") != 0 || unlink("/fd_etxt_m") != 0)
    fail("cleanup /fd_etxt_m failed");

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
  test_heap_base_and_stack_guard();
  test_async_vfs_concurrency();
  test_dynamic_vfile_and_pipe_pools();
  test_etxtbsy_write_exec_exclusion();
  printf("ALL FDTESTS PASSED [TOKEN:FD_CENTRAL_VFSD_OK_9481]\n");
  exit(0);
}
