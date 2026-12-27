// SPDX-License-Identifier: BSD-2-Clause
// Comprehensive dual-architecture three-way OS performance benchmark suite.
// Compiles identically across Group C (9-service microkernel) and, with
// -DMB_MONOLITHIC, Group A / Group B v2 monolithic baselines.
// Measures strictly bounded workload loops via zero-trap U-mode rdtime()
// nanosecond timestamps (sampled before printf/UART output).
//
// Subcommands:
//   microbench noop               - immediate exit(0) target for fork+exec bench
//   microbench ipc                - getpid, pipe (136B & 4KiB), plus notify/sync IPC/grant/AsyncCall
//   microbench mttr               - sequential per-service crash-to-ready MTTR (all 8 services)
//   microbench mttr_one <svc>     - clean single-target decomposed MTTR (pid_ns + e2e_ns)
//   microbench mttr_avalanche     - concurrent 6-service crash-to-ready MTTR (clean boot)
//   microbench fs                 - block-size sweep (512B/4K/16K), dcache stat, meta, 3-FS conc
//   microbench proc               - empty fork+exit, 4MiB COW fork, fork+exec
//   microbench smp                - 4-pair parallel IPC/pipe + 3-FS concurrent I/O (CPUS=1..4)
//   microbench tax                - 0..3-hop isolation tax ladder, 48K hot read, 192K cold read

#ifdef MB_MONOLITHIC
#include "kernel/types.h"
#include "kernel/param.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"
#else
#include "kernel/include/types.h"
#include "kernel/include/param.h"
#include "kernel/include/ipc.h"
#include "include/stat.h"
#include "include/fcntl.h"
#include "include/file.h"
#include "abi/pm_abi.h"
#include "abi/timer_abi.h"
#include "user/lib/user.h"
#endif

#define BENCH_SYSCALL_N    20000
#define BENCH_NOTIFY_N     20000
#define BENCH_IPC_RTT_N    10000
#define BENCH_PIPE_RTT_N    2000
#define BENCH_PIPE_4K_N      128
#define BENCH_ASYNC_N       4000
#define BENCH_ASYNC_BATCH     16
#define BENCH_STAT_N        2000
#define BENCH_META_N         100
#define BENCH_FORK_EMPTY_N   200
#define BENCH_FORK_COW_N     100
#define BENCH_FORK_EXEC_N     50
#define BENCH_SMP_IPC_W        4
#define BENCH_SMP_IPC_N     5000
#define BENCH_SMP_PIPE_N     500
#define TAX_FSTAT_VFS_N     5000
#define TAX_DUPCLOSE_N      5000
#define TAX_FSTAT_FS_N      3000
#define TAX_OPENCLOSE_N     1000
#define TAX_HOT_BYTES      (48 * 1024)
#define TAX_COLD_BYTES     (192 * 1024)

#define PIPE_RTT_REQ_BYTES    96
#define PIPE_RTT_REP_BYTES    40
#define PIPE_RTT_TOTAL_BYTES (PIPE_RTT_REQ_BYTES + PIPE_RTT_REP_BYTES)
#define PIPE_BULK_BYTES     4096

#define MAX_GRANT_BYTES    65536
#define MAX_FS_BS          16384
#define COW_HEAP_BYTES     (4 * 1024 * 1024)

// Keep shared I/O buffers in static BSS (identical .bss across all 3 groups).
static uchar g_pipe_buf[PIPE_BULK_BYTES];
static uchar g_fs_wbuf[MAX_FS_BS];
static uchar g_fs_rbuf[MAX_FS_BS];

// =========================================================================
// Zero-Trap Hardware Nanosecond Timer (RV64 10 MHz / LA64 cpucfg(4)/(5))
// =========================================================================

#ifdef ARCH_LOONGARCH
static uint64 g_la_freq_hz;

static inline uint32
la_cpucfg(uint32 reg)
{
  uint32 val;
  asm volatile("cpucfg %0, %1" : "=r"(val) : "r"(reg));
  return val;
}

static void
arch_time_init(void)
{
  if(g_la_freq_hz != 0)
    return;
  uint64 base = (uint64)la_cpucfg(4);
  uint32 cfg5 = la_cpucfg(5);
  uint64 mul = (uint64)(cfg5 & 0xffffU);
  uint64 div = (uint64)((cfg5 >> 16) & 0xffffU);
  uint64 freq = 0;
  if(base != 0 && mul != 0 && div != 0)
    freq = (base * mul) / div;
  if(freq < 1000000ULL || freq > 10000000000ULL)
    freq = 100000000ULL;
  g_la_freq_hz = freq;
}

static inline uint64
arch_cycles_to_ns(uint64 dt_cycles)
{
  if(g_la_freq_hz == 100000000ULL)
    return dt_cycles * 10ULL;
  uint64 sec = dt_cycles / g_la_freq_hz;
  uint64 rem = dt_cycles % g_la_freq_hz;
  return sec * 1000000000ULL + (rem * 1000000000ULL) / g_la_freq_hz;
}
#else
static void
arch_time_init(void)
{
}

static inline uint64
arch_cycles_to_ns(uint64 dt_cycles)
{
  return dt_cycles * 100ULL;
}
#endif

static inline uint64
arch_time_ns(void)
{
  return arch_cycles_to_ns(rdtime());
}

// =========================================================================
// 64-Bit-Safe Output & I/O Helpers (immune to legacy 32-bit user printf)
// =========================================================================

static int
write_all(int fd, const void *buf, int len)
{
  const char *p = (const char *)buf;
  int off = 0;
  while(off < len){
    int n = write(fd, p + off, len - off);
    if(n <= 0)
      return -1;
    off += n;
  }
  return 0;
}

static int
read_all(int fd, void *buf, int len)
{
  char *p = (char *)buf;
  int off = 0;
  while(off < len){
    int n = read(fd, p + off, len - off);
    if(n <= 0)
      return -1;
    off += n;
  }
  return 0;
}

static int
append_str(char *dst, int pos, const char *s)
{
  while(*s)
    dst[pos++] = *s++;
  dst[pos] = '\0';
  return pos;
}

static int
append_u64(char *dst, int pos, uint64 val)
{
  char tmp[24];
  int n = 0;
  do {
    tmp[n++] = (char)('0' + (int)(val % 10ULL));
    val /= 10ULL;
  } while(val != 0);
  while(--n >= 0)
    dst[pos++] = tmp[n];
  dst[pos] = '\0';
  return pos;
}

static int
append_i32(char *dst, int pos, int val)
{
  if(val < 0){
    dst[pos++] = '-';
    return append_u64(dst, pos, (uint64)(-(long long)val));
  }
  return append_u64(dst, pos, (uint64)val);
}

static void
mb_start(const char *name, int iters, int bytes)
{
  printf("[MB] START %s iters=%d bytes=%d\n", name, iters, bytes);
}

static void
mb_end(const char *name, int ok, int ticks, uint64 ns)
{
  char line[128];
  int pos = 0;
  pos = append_str(line, pos, "[MB] END ");
  pos = append_str(line, pos, name);
  pos = append_str(line, pos, ok ? " ok=1 ticks=" : " ok=0 ticks=");
  pos = append_i32(line, pos, ticks);
  pos = append_str(line, pos, " ns=");
  pos = append_u64(line, pos, ns);
  line[pos++] = '\n';
  line[pos] = '\0';
  (void)write_all(1, line, pos);
}

static int
write_probe_file(const char *path, const char *data)
{
  int fd = open(path, O_CREATE | O_WRONLY | O_TRUNC);
  if(fd < 0)
    return -1;
  int len = (int)strlen(data);
  int ok = (write_all(fd, data, len) == 0);
  close(fd);
  return ok ? 0 : -1;
}

#ifndef MB_MONOLITHIC
struct cap_grant_spec {
  int    src_cap;
  uint32 rights;
  uint64 badge;
};

// Spawn a child via procd's FROZEN pre-start assembly with explicit capabilities.
static int
fork_with_caps(const struct cap_grant_spec *specs, int nspecs, int *out_slots)
{
  if(nspecs < 0 || nspecs > 8)
    return -1;

  struct pm_cap_spec pm_specs[8];
  memset(pm_specs, 0, sizeof(pm_specs));
  for(int i = 0; i < nspecs; i++){
    pm_specs[i].src_cap = specs[i].src_cap;
    pm_specs[i].rights = specs[i].rights;
    pm_specs[i].badge = specs[i].badge;
    pm_specs[i].name[0] = '_';
    pm_specs[i].name[1] = 'm';
    pm_specs[i].name[2] = 'b';
    pm_specs[i].name[3] = '.';
    pm_specs[i].name[4] = (char)('0' + i);
    pm_specs[i].name[5] = '\0';
  }

  int pid = proc_fork_cfg(0, PROC_TIER_FREE, nspecs > 0 ? pm_specs : 0, nspecs);
  if(pid < 0)
    return -1;
  if(pid == 0){
    int vcap = vfs_cap();
    int pcap = procd_cap();
    int tcap = timerd_cap();
    int scap = srvd_cap();
    for(int i = 0; i < nspecs; i++){
      char cname[8] = { '_', 'm', 'b', '.', (char)('0' + i), '\0' };
      int s = ipc_cap_find(cname);
      if(s < 0 || ipc_cap_set_name(s, 0) != EIPC_OK)
        exit(1);
      out_slots[i] = s;
    }
    for(int s = 0; s < NOIPC; s++){
      if(s == vcap || s == pcap || s == tcap || s == scap)
        continue;
      int keep = 0;
      for(int i = 0; i < nspecs; i++){
        if(out_slots[i] == s){
          keep = 1;
          break;
        }
      }
      if(!keep)
        ipc_close(s);
    }
    return 0;
  }
  return pid;
}
#endif

// =========================================================================
// Suite 1: Core Syscall, Pipe & Microkernel IPC Microbenchmarks
// =========================================================================

static int
bench_syscall_getpid(void)
{
  int mypid = getpid();
  int ok = 1;
  (void)getpid(); // untimed warmup
  mb_start("syscall_getpid", BENCH_SYSCALL_N, 0);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < BENCH_SYSCALL_N; i++){
    if(getpid() != mypid){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("syscall_getpid", ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
bench_pipe_rtt(void)
{
  int p2c[2], c2p[2];
  if(pipe(p2c) < 0 || pipe(c2p) < 0)
    return 1;

  int pid = fork();
  if(pid < 0){
    close(p2c[0]); close(p2c[1]);
    close(c2p[0]); close(c2p[1]);
    return 1;
  }
  if(pid == 0){
    close(p2c[1]);
    close(c2p[0]);
    uint64 rbuf[PIPE_RTT_REQ_BYTES / sizeof(uint64)];
    uint64 wbuf[PIPE_RTT_REP_BYTES / sizeof(uint64)];
    memset(wbuf, 0, sizeof(wbuf));
    for(int i = 0; i < BENCH_PIPE_RTT_N + 1; i++){
      if(read_all(p2c[0], rbuf, PIPE_RTT_REQ_BYTES) < 0)
        exit(1);
      wbuf[0] = rbuf[0] + 1;
      if(write_all(c2p[1], wbuf, PIPE_RTT_REP_BYTES) < 0)
        exit(1);
    }
    close(p2c[0]);
    close(c2p[1]);
    exit(0);
  }

  close(p2c[0]);
  close(c2p[1]);
  uint64 wbuf[PIPE_RTT_REQ_BYTES / sizeof(uint64)];
  uint64 rbuf[PIPE_RTT_REP_BYTES / sizeof(uint64)];
  memset(wbuf, 0, sizeof(wbuf));
  memset(rbuf, 0, sizeof(rbuf));
  int ok = (write_all(p2c[1], wbuf, PIPE_RTT_REQ_BYTES) == 0 &&
            read_all(c2p[0], rbuf, PIPE_RTT_REP_BYTES) == 0);

  mb_start("pipe_rtt", BENCH_PIPE_RTT_N, PIPE_RTT_TOTAL_BYTES);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; ok && i < BENCH_PIPE_RTT_N; i++){
    wbuf[0] = (uint64)i;
    if(write_all(p2c[1], wbuf, PIPE_RTT_REQ_BYTES) < 0 ||
       read_all(c2p[0], rbuf, PIPE_RTT_REP_BYTES) < 0 ||
       rbuf[0] != (uint64)(i + 1)){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("pipe_rtt", ok, dt, ns_dt);

  close(p2c[1]);
  close(c2p[0]);
  int st = -1;
  wait(&st);
  return (ok && st == 0) ? 0 : 1;
}

static int
bench_pipe_4k(void)
{
  for(int i = 0; i < PIPE_BULK_BYTES; i++)
    g_pipe_buf[i] = (uchar)((i * 17 + 3) & 0xff);

  int p2c[2], c2p[2];
  if(pipe(p2c) < 0 || pipe(c2p) < 0)
    return 1;

  int pid = fork();
  if(pid < 0){
    close(p2c[0]); close(p2c[1]);
    close(c2p[0]); close(c2p[1]);
    return 1;
  }
  if(pid == 0){
    close(p2c[1]);
    close(c2p[0]);
    // 1 untimed warmup chunk +ack so both endpoints are hot and synchronized.
    uint64 ack = 1;
    if(read_all(p2c[0], g_pipe_buf, PIPE_BULK_BYTES) < 0 ||
       write_all(c2p[1], &ack, sizeof(ack)) < 0)
      exit(1);

    uint64 csum = 0;
    for(int i = 0; i < BENCH_PIPE_4K_N; i++){
      if(read_all(p2c[0], g_pipe_buf, PIPE_BULK_BYTES) < 0)
        exit(2);
      csum += (uint64)g_pipe_buf[0] + (uint64)g_pipe_buf[PIPE_BULK_BYTES - 1];
    }
    if(write_all(c2p[1], &csum, sizeof(csum)) < 0)
      exit(3);
    close(p2c[0]);
    close(c2p[1]);
    exit(0);
  }

  close(p2c[0]);
  close(c2p[1]);
  uint64 ack = 0;
  int ok = (write_all(p2c[1], g_pipe_buf, PIPE_BULK_BYTES) == 0 &&
            read_all(c2p[0], &ack, sizeof(ack)) == 0 && ack == 1);
  uint64 expect_csum = (uint64)BENCH_PIPE_4K_N *
    ((uint64)g_pipe_buf[0] + (uint64)g_pipe_buf[PIPE_BULK_BYTES - 1]);

  mb_start("pipe_4K", BENCH_PIPE_4K_N, PIPE_BULK_BYTES);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; ok && i < BENCH_PIPE_4K_N; i++){
    if(write_all(p2c[1], g_pipe_buf, PIPE_BULK_BYTES) < 0){
      ok = 0;
      break;
    }
  }
  uint64 got_csum = 0;
  if(ok && (read_all(c2p[0], &got_csum, sizeof(got_csum)) < 0 ||
            got_csum != expect_csum))
    ok = 0;
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("pipe_4K", ok, dt, ns_dt);

  close(p2c[1]);
  close(c2p[0]);
  int st = -1;
  wait(&st);
  return (ok && st == 0) ? 0 : 1;
}

#ifndef MB_MONOLITHIC
static int
bench_ipc_notify(void)
{
  int ep = ipc_ep_create();
  if(ep < 0)
    return 1;
  int rcap = ipc_cap_mint(ep, CAP_R, 0);
  int ncap = ipc_cap_mint(ep, CAP_N, 0);
  ipc_close(ep);
  if(rcap < 0 || ncap < 0){
    if(rcap >= 0) ipc_close(rcap);
    if(ncap >= 0) ipc_close(ncap);
    return 1;
  }

  int ok = 1;
  mb_start("ipc_notify", BENCH_NOTIFY_N, 8);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < BENCH_NOTIFY_N; i++){
    uint64 bit = 1ULL << (i & 63);
    if(ipc_notify(ncap, bit) != EIPC_OK){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;

  // Verify coalesced notification bits actually arrived (outside timed window).
  struct ipc_msg msg;
  memset(&msg, 0, sizeof(msg));
  if(ipc_recv_flags(rcap, &msg, IPC_RECV_EVENTS_ONLY) != EIPC_OK ||
     msg.type != IPC_MSG_NOTIFY || msg.notify != ~0ULL)
    ok = 0;

  mb_end("ipc_notify", ok, dt, ns_dt);
  ipc_close(ncap);
  ipc_close(rcap);
  return ok ? 0 : 1;
}

static int
bench_ipc_rtt(void)
{
  int ep = ipc_ep_create();
  if(ep < 0)
    return 1;
  int cli_cap = ipc_cap_mint(ep, CAP_W, 1);
  struct cap_grant_spec spec = { ep, CAP_R, 0 };
  int srv_r = -1;
  int srv_pid = fork_with_caps(&spec, 1, &srv_r);
  if(srv_pid == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));
    uint64 prev = 0;
    for(int i = 0; i < BENCH_IPC_RTT_N + 1; i++){
      if(ipc_reply_recv(srv_r, prev, prev ? &rep : 0, &msg) != EIPC_OK ||
         msg.type != IPC_MSG_REQUEST)
        exit(1);
      rep.status = EIPC_OK;
      rep.data[0] = msg.req.data[0] + 1;
      prev = msg.req.rcvid;
    }
    ipc_reply(prev, &rep);
    ipc_close(srv_r);
    exit(0);
  }
  ipc_close(ep);
  if(srv_pid < 0){
    ipc_close(cli_cap);
    return 1;
  }

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  int ok = (ipc_call(cli_cap, &req, &resp) == EIPC_OK); // warmup

  mb_start("ipc_rtt", BENCH_IPC_RTT_N,
           (int)(sizeof(struct ipc_msg) + sizeof(struct ipc_reply_msg)));
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; ok && i < BENCH_IPC_RTT_N; i++){
    req.data[0] = (uint64)i;
    if(ipc_call(cli_cap, &req, &resp) != EIPC_OK ||
       resp.data[0] != (uint64)(i + 1)){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("ipc_rtt", ok, dt, ns_dt);

  ipc_close(cli_cap);
  int st = -1;
  wait(&st);
  return (ok && st == 0) ? 0 : 1;
}

static int
bench_grant_size(const char *name, int len, int iters)
{
  char *raw = sbrk(2 * MAX_GRANT_BYTES);
  if(raw == SBRK_ERROR)
    return 1;
  uchar *grant_src = (uchar *)raw;
  uchar *grant_dst = (uchar *)(raw + MAX_GRANT_BYTES);
  for(int i = 0; i < len; i++)
    grant_src[i] = (uchar)((i * 13 + 7) & 0xff);

  int ep = ipc_ep_create();
  if(ep < 0){
    sbrk(-2 * MAX_GRANT_BYTES);
    return 1;
  }
  int cli_cap = ipc_cap_mint(ep, CAP_W, 1);
  struct cap_grant_spec spec = { ep, CAP_R, 0 };
  int srv_r = -1;
  int srv_pid = fork_with_caps(&spec, 1, &srv_r);
  if(srv_pid == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));
    uint64 prev = 0;
    for(int i = 0; i < iters + 1; i++){
      if(ipc_reply_recv(srv_r, prev, prev ? &rep : 0, &msg) != EIPC_OK ||
         msg.type != IPC_MSG_REQUEST)
        exit(1);
      if(ipc_grant_read(msg.req.rcvid, 0, grant_dst, 0, (uint64)len) != EIPC_OK)
        exit(2);
      rep.status = EIPC_OK;
      rep.data[0] = (uint64)grant_dst[0] + (uint64)grant_dst[len - 1];
      prev = msg.req.rcvid;
    }
    ipc_reply(prev, &rep);
    ipc_close(srv_r);
    exit(0);
  }
  ipc_close(ep);
  if(srv_pid < 0){
    ipc_close(cli_cap);
    sbrk(-2 * MAX_GRANT_BYTES);
    return 1;
  }

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant g;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  g.va = (uint64)grant_src;
  g.len = (uint32)len;
  g.flags = IPC_GRANT_R;

  uint64 expect_sum = (uint64)grant_src[0] + (uint64)grant_src[len - 1];
  int ok = (ipc_call_grant(cli_cap, &req, &resp, &g, 1) == EIPC_OK &&
            resp.data[0] == expect_sum);

  mb_start(name, iters, len);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; ok && i < iters; i++){
    if(ipc_call_grant(cli_cap, &req, &resp, &g, 1) != EIPC_OK ||
       resp.data[0] != expect_sum){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end(name, ok, dt, ns_dt);

  ipc_close(cli_cap);
  int st = -1;
  wait(&st);
  sbrk(-2 * MAX_GRANT_BYTES);
  return (ok && st == 0) ? 0 : 1;
}

static int
bench_async_depth(const char *name, int depth, int total)
{
  int srv_ep = ipc_ep_create();
  int rep_ep = ipc_ep_create();
  if(srv_ep < 0 || rep_ep < 0){
    if(srv_ep >= 0) ipc_close(srv_ep);
    if(rep_ep >= 0) ipc_close(rep_ep);
    return 1;
  }
  int srv_w = ipc_cap_mint(srv_ep, CAP_W, 1);
  int rep_r = ipc_cap_mint(rep_ep, CAP_R, 0);
  ipc_close(rep_ep);

  struct cap_grant_spec spec = { srv_ep, CAP_R, 0 };
  int srv_r = -1;
  int srv_pid = fork_with_caps(&spec, 1, &srv_r);
  if(srv_pid == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));
    uint64 prev = 0;
    for(int i = 0; i < total + 1; i++){
      if(ipc_reply_recv(srv_r, prev, prev ? &rep : 0, &msg) != EIPC_OK ||
         msg.type != IPC_MSG_REQUEST)
        exit(1);
      rep.status = EIPC_OK;
      rep.data[0] = msg.req.data[0] + 1;
      prev = msg.req.rcvid;
    }
    ipc_reply(prev, &rep);
    ipc_close(srv_r);
    exit(0);
  }
  ipc_close(srv_ep);
  if(srv_pid < 0){
    ipc_close(srv_w);
    ipc_close(rep_r);
    return 1;
  }

  // Warmup 1 async call so server is parked inside ipc_reply_recv.
  struct ipc_request_msg req;
  struct ipc_msg ev;
  struct ipc_async_done done[BENCH_ASYNC_BATCH];
  memset(&req, 0, sizeof(req));
  int ok = 1;
  if(ipc_acall(srv_w, rep_r, 999999ULL, &req, 0, 0) != EIPC_OK ||
     ipc_recv(rep_r, &ev) != EIPC_OK ||
     ev.type != IPC_MSG_ASYNC ||
     ev.async.more != 0 ||
     ev.async.ipc_ret != EIPC_OK)
    ok = 0;

  mb_start(name, total, depth);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int sent = 0, reaped = 0;
  while(ok && reaped < total){
    while(sent < total && (sent - reaped) < depth){
      req.data[0] = (uint64)sent;
      if(ipc_acall(srv_w, rep_r, (uint64)sent, &req, 0, 0) != EIPC_OK){
        ok = 0;
        break;
      }
      sent++;
    }
    if(!ok)
      break;
    if(ipc_recv(rep_r, &ev) != EIPC_OK || ev.type != IPC_MSG_ASYNC){
      ok = 0;
      break;
    }
    done[0] = ev.async;
    int n = 1;
    if(ev.async.more > 0){
      int r = ipc_areap(rep_r, done + 1, BENCH_ASYNC_BATCH - 1);
      if(r <= 0){
        ok = 0;
        break;
      }
      n += r;
    }
    for(int k = 0; k < n; k++){
      if(done[k].ipc_ret != EIPC_OK ||
         done[k].reply.data[0] != done[k].cookie + 1){
        ok = 0;
        break;
      }
      reaped++;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end(name, ok, dt, ns_dt);

  ipc_close(rep_r);
  ipc_close(srv_w);
  int st = -1;
  wait(&st);
  return (ok && st == 0) ? 0 : 1;
}
#endif

static int
run_ipc_suite(void)
{
  int fail = 0;
  fail |= bench_syscall_getpid();
#ifndef MB_MONOLITHIC
  fail |= bench_ipc_notify();
  fail |= bench_ipc_rtt();
#endif
  fail |= bench_pipe_rtt();
  fail |= bench_pipe_4k();
#ifndef MB_MONOLITHIC
  fail |= bench_grant_size("grant_64B", 64, 5000);
  fail |= bench_grant_size("grant_512B", 512, 5000);
  fail |= bench_grant_size("grant_4K", 4096, 4000);
  fail |= bench_grant_size("grant_16K", 16384, 2000);
  fail |= bench_grant_size("grant_64K", 65536, 1000);
  fail |= bench_async_depth("async_d1", 1, BENCH_ASYNC_N);
  fail |= bench_async_depth("async_d4", 4, BENCH_ASYNC_N);
  fail |= bench_async_depth("async_d8", 8, BENCH_ASYNC_N);
  fail |= bench_async_depth("async_d16", 16, BENCH_ASYNC_N);
#endif
  return fail;
}

// =========================================================================
// Suite 2: Per-Service Decomposed Crash-to-Ready MTTR (pid_ns + e2e_ns)
// =========================================================================

#ifndef MB_MONOLITHIC
static int
poll_new_pid(const char *name, int old_pid, uint max_ticks)
{
  uint t0 = (uint)uptime();
  while((uint)uptime() - t0 < max_ticks){
    int p = findsrvpid(name);
    if(p > 0 && p != old_pid)
      return p;
  }
  return -1;
}

static int
poll_read_probe(const char *path, const char *expect, uint max_ticks)
{
  uint t0 = (uint)uptime();
  int elen = (int)strlen(expect);
  char buf[64];
  while((uint)uptime() - t0 < max_ticks){
    int fd = open(path, O_RDONLY);
    if(fd >= 0){
      memset(buf, 0, sizeof(buf));
      int n = read(fd, buf, elen);
      close(fd);
      if(n == elen && memcmp(buf, expect, (uint)elen) == 0)
        return 0;
    }
  }
  return -1;
}

// Retry printing a line across console/uart restarts until write(1, ...) succeeds.
static int
retry_write_line(const char *line, uint max_ticks)
{
  int len = (int)strlen(line);
  uint t0 = (uint)uptime();
  while((uint)uptime() - t0 < max_ticks){
    if(write(1, line, len) == len)
      return 0;
  }
  return -1;
}

static int
mb_end_mttr(const char *name, int ok, int ticks, uint64 e2e_ns, uint64 pid_ns, uint retry_ticks)
{
  char line[160];
  int pos = 0;
  pos = append_str(line, pos, "[MB] END ");
  pos = append_str(line, pos, name);
  pos = append_str(line, pos, ok ? " ok=1 ticks=" : " ok=0 ticks=");
  pos = append_i32(line, pos, ticks < 0 ? 0 : ticks);
  pos = append_str(line, pos, " ns=");
  pos = append_u64(line, pos, e2e_ns);
  pos = append_str(line, pos, " pid_ns=");
  pos = append_u64(line, pos, pid_ns);
  line[pos++] = '\n';
  line[pos] = '\0';

  if(retry_ticks > 0)
    return retry_write_line(line, retry_ticks);
  return write_all(1, line, pos);
}

static int
restore_stdio_poll(uint max_ticks)
{
  uint t0 = (uint)uptime();
  while((uint)uptime() - t0 < max_ticks){
    close(0);
    close(1);
    close(2);
    int fd = open("console", O_RDWR);
    if(fd < 0){
      mknod("console", CONSOLE, 0);
      fd = open("console", O_RDWR);
    }
    if(fd == 0){
      if(dup(0) == 1 && dup(0) == 2)
        return 0;
    }
  }
  return -1;
}

static int
mttr_timerd(void)
{
  int old = findsrvpid("timerd");
  int tcap = timerd_cap();
  if(old <= 0 || tcap < 0)
    return 1;

  mb_start("mttr_timerd", 1, old);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int ok = (kill(old) == 0);
  int npid = ok ? poll_new_pid("timerd", old, 50) : -1;
  uint64 pid_ns = arch_time_ns() - ns0;
  if(npid <= 0)
    ok = 0;
  if(ok){
    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    memset(&req, 0, sizeof(req));
    req.tag = TIMER_OP_PING;
    uint w0 = (uint)uptime();
    int ready = 0;
    while((uint)uptime() - w0 < 50){
      memset(&resp, 0, sizeof(resp));
      if(ipc_call(tcap, &req, &resp) == EIPC_OK && resp.status == 0){
        ready = 1;
        break;
      }
    }
    if(!ready)
      ok = 0;
  }
  uint64 e2e_ns = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  if(mb_end_mttr("mttr_timerd", ok, dt, e2e_ns, pid_ns, 0) < 0)
    return 1;
  return ok ? 0 : 1;
}

static int
mttr_console_stack(const char *svc, const char *tag)
{
  int old = findsrvpid(svc);
  if(old <= 0)
    return 1;

  mb_start(tag, 1, old);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int ok = (kill(old) == 0);
  int npid = ok ? poll_new_pid(svc, old, 80) : -1;
  uint64 pid_ns = arch_time_ns() - ns0;
  if(npid <= 0)
    ok = 0;
  // Probe actual end-to-end console -> uartd TX pipeline BEFORE sampling e2e_ns.
  if(ok && retry_write_line("[MB] MTTR_TX_OK\n", 80) < 0)
    ok = 0;
  uint64 e2e_ns = arch_time_ns() - ns0;
  int dt = uptime() - t0;

  if(mb_end_mttr(tag, ok, dt, e2e_ns, pid_ns, 80) < 0)
    return 1;
  return ok ? 0 : 1;
}

static int
mttr_ext2d(void)
{
  mkdir("/m_ext2");
  if(mount("ext2", "/m_ext2", 2) < 0)
    return 1;
  if(write_probe_file("/m_ext2/mttr.dat", "MTTR_EXT2_OK") < 0)
    return 1;

  int old = findsrvpid("ext2d");
  if(old <= 0)
    return 1;

  mb_start("mttr_ext2d", 1, old);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int ok = (kill(old) == 0);
  if(ok && poll_new_pid("ext2d", old, 80) <= 0)
    ok = 0;
  uint64 pid_ns = arch_time_ns() - ns0;
  if(ok && poll_read_probe("/m_ext2/mttr.dat", "MTTR_EXT2_OK", 80) < 0)
    ok = 0;
  uint64 e2e_ns = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  if(mb_end_mttr("mttr_ext2d", ok, dt, e2e_ns, pid_ns, 0) < 0)
    ok = 0;

  unlink("/m_ext2/mttr.dat");
  umount("/m_ext2");
  unlink("/m_ext2");
  return ok ? 0 : 1;
}

static int
mttr_fat32d(void)
{
  mkdir("/m_fat");
  if(mount("fat32", "/m_fat", 3) < 0)
    return 1;
  if(write_probe_file("/m_fat/MTTR.TXT", "MTTR_FAT32_OK") < 0)
    return 1;

  int old = findsrvpid("fat32d");
  if(old <= 0)
    return 1;

  mb_start("mttr_fat32d", 1, old);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int ok = (kill(old) == 0);
  if(ok && poll_new_pid("fat32d", old, 80) <= 0)
    ok = 0;
  uint64 pid_ns = arch_time_ns() - ns0;
  if(ok && poll_read_probe("/m_fat/MTTR.TXT", "MTTR_FAT32_OK", 80) < 0)
    ok = 0;
  uint64 e2e_ns = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  if(mb_end_mttr("mttr_fat32d", ok, dt, e2e_ns, pid_ns, 0) < 0)
    ok = 0;

  unlink("/m_fat/MTTR.TXT");
  umount("/m_fat");
  unlink("/m_fat");
  return ok ? 0 : 1;
}

static int
mttr_virtio_diskd(void)
{
  unlink("/mttr_blk2.dat");
  int old = findsrvpid("virtio_diskd");
  if(old <= 0)
    return 1;

  mb_start("mttr_virtio_diskd", 1, old);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int ok = (kill(old) == 0);
  if(ok && poll_new_pid("virtio_diskd", old, 80) <= 0)
    ok = 0;
  uint64 pid_ns = arch_time_ns() - ns0;
  if(ok){
    // Force a real disk write+read through the restarted virtio_diskd.
    uint w0 = (uint)uptime();
    int ready = 0;
    while((uint)uptime() - w0 < 80){
      if(write_probe_file("/mttr_blk2.dat", "MTTR_BLK_OK") == 0 &&
         poll_read_probe("/mttr_blk2.dat", "MTTR_BLK_OK", 10) == 0){
        ready = 1;
        break;
      }
    }
    if(!ready)
      ok = 0;
  }
  uint64 e2e_ns = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  if(mb_end_mttr("mttr_virtio_diskd", ok, dt, e2e_ns, pid_ns, 0) < 0)
    ok = 0;

  unlink("/mttr_blk2.dat");
  return ok ? 0 : 1;
}

static int
mttr_xv6fsd(void)
{
  if(write_probe_file("/mttr_xv6.dat", "MTTR_XV6_OK") < 0)
    return 1;
  int old = findsrvpid("xv6fsd");
  if(old <= 0)
    return 1;

  mb_start("mttr_xv6fsd", 1, old);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int ok = (kill(old) == 0);
  if(ok && poll_new_pid("xv6fsd", old, 80) <= 0)
    ok = 0;
  uint64 pid_ns = arch_time_ns() - ns0;
  if(ok && poll_read_probe("/mttr_xv6.dat", "MTTR_XV6_OK", 80) < 0)
    ok = 0;
  uint64 e2e_ns = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  if(mb_end_mttr("mttr_xv6fsd", ok, dt, e2e_ns, pid_ns, 0) < 0)
    ok = 0;

  unlink("/mttr_xv6.dat");
  return ok ? 0 : 1;
}

static int
mttr_vfsd(void)
{
  if(write_probe_file("/mttr_vfs.dat", "MTTR_VFS_OK") < 0)
    return 1;
  int old = findsrvpid("vfsd");
  if(old <= 0)
    return 1;

  mb_start("mttr_vfsd", 1, old);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int ok = (kill(old) == 0);
  if(ok && poll_new_pid("vfsd", old, 80) <= 0)
    ok = 0;
  uint64 pid_ns = arch_time_ns() - ns0;
  if(ok && restore_stdio_poll(80) < 0)
    ok = 0;
  if(ok && poll_read_probe("/mttr_vfs.dat", "MTTR_VFS_OK", 80) < 0)
    ok = 0;
  uint64 e2e_ns = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  if(mb_end_mttr("mttr_vfsd", ok, dt, e2e_ns, pid_ns, 80) < 0)
    ok = 0;

  unlink("/mttr_vfs.dat");
  return ok ? 0 : 1;
}

static int
run_mttr_avalanche(void)
{
  mkdir("/m_ext2");
  mkdir("/m_fat");
  if(mount("ext2", "/m_ext2", 2) < 0 || mount("fat32", "/m_fat", 3) < 0)
    return 1;
  if(write_probe_file("/av_r.dat", "AV_ROOT_OK") < 0 ||
     write_probe_file("/m_ext2/av_e.dat", "AV_EXT2_OK") < 0 ||
     write_probe_file("/m_fat/AV_F.TXT", "AV_FAT_OK") < 0)
    return 1;

  int old_blk  = findsrvpid("virtio_diskd");
  int old_xv6  = findsrvpid("xv6fsd");
  int old_ext2 = findsrvpid("ext2d");
  int old_fat  = findsrvpid("fat32d");
  int old_uart = findsrvpid("uartd");
  int old_con  = findsrvpid("consoled");
  if(old_blk <= 0 || old_xv6 <= 0 || old_ext2 <= 0 ||
     old_fat <= 0 || old_uart <= 0 || old_con <= 0)
    return 1;

  mb_start("mttr_avalanche6", 6, 0);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  int ok = 1;
  if(kill(old_blk) < 0 || kill(old_xv6) < 0 || kill(old_ext2) < 0 ||
     kill(old_fat) < 0 || kill(old_uart) < 0 || kill(old_con) < 0)
    ok = 0;

  if(ok && poll_new_pid("virtio_diskd", old_blk, 100) <= 0) ok = 0;
  if(ok && poll_new_pid("uartd", old_uart, 100) <= 0)       ok = 0;
  if(ok && poll_new_pid("consoled", old_con, 100) <= 0)     ok = 0;
  if(ok && poll_new_pid("xv6fsd", old_xv6, 100) <= 0)       ok = 0;
  if(ok && poll_new_pid("ext2d", old_ext2, 100) <= 0)       ok = 0;
  if(ok && poll_new_pid("fat32d", old_fat, 100) <= 0)       ok = 0;
  uint64 pid_ns = arch_time_ns() - ns0;

  if(ok && poll_read_probe("/av_r.dat", "AV_ROOT_OK", 100) < 0)          ok = 0;
  if(ok && poll_read_probe("/m_ext2/av_e.dat", "AV_EXT2_OK", 100) < 0)   ok = 0;
  if(ok && poll_read_probe("/m_fat/AV_F.TXT", "AV_FAT_OK", 100) < 0)     ok = 0;
  if(ok && retry_write_line("[MB] MTTR_TX_OK\n", 100) < 0)               ok = 0;
  uint64 e2e_ns = arch_time_ns() - ns0;
  int dt = uptime() - t0;

  if(mb_end_mttr("mttr_avalanche6", ok, dt, e2e_ns, pid_ns, 100) < 0)
    ok = 0;

  unlink("/av_r.dat");
  unlink("/m_ext2/av_e.dat");
  unlink("/m_fat/AV_F.TXT");
  umount("/m_ext2");
  umount("/m_fat");
  unlink("/m_ext2");
  unlink("/m_fat");
  return ok ? 0 : 1;
}

static int
run_mttr_one(const char *svc)
{
  if(strcmp(svc, "timerd") == 0)
    return mttr_timerd();
  if(strcmp(svc, "uartd") == 0)
    return mttr_console_stack("uartd", "mttr_uartd");
  if(strcmp(svc, "consoled") == 0)
    return mttr_console_stack("consoled", "mttr_consoled");
  if(strcmp(svc, "virtio_diskd") == 0)
    return mttr_virtio_diskd();
  if(strcmp(svc, "xv6fsd") == 0)
    return mttr_xv6fsd();
  if(strcmp(svc, "vfsd") == 0)
    return mttr_vfsd();
  if(strcmp(svc, "ext2d") == 0)
    return mttr_ext2d();
  if(strcmp(svc, "fat32d") == 0)
    return mttr_fat32d();
  if(strcmp(svc, "avalanche") == 0 || strcmp(svc, "avalanche6") == 0)
    return run_mttr_avalanche();
  printf("unknown mttr_one service: %s\n", svc);
  return 1;
}

static int
run_mttr_suite(void)
{
  int fail = 0;
  fail |= mttr_timerd();
  fail |= mttr_console_stack("uartd", "mttr_uartd");
  fail |= mttr_console_stack("consoled", "mttr_consoled");
  fail |= mttr_ext2d();
  fail |= mttr_fat32d();
  fail |= mttr_virtio_diskd();
  fail |= mttr_xv6fsd();
  fail |= mttr_vfsd();
  return fail;
}
#endif

// =========================================================================
// Suite 3: Multi-Dimensional Filesystem & VFS Benchmarks
// =========================================================================

static int
fs_rw_pass(const char *path, int total, int bs, int do_write)
{
  if(do_write){
    int fd = open(path, O_CREATE | O_WRONLY | O_TRUNC);
    if(fd < 0)
      return -1;
    for(int off = 0; off < total; off += bs){
      int chunk = total - off;
      if(chunk > bs) chunk = bs;
      if(write_all(fd, g_fs_wbuf, chunk) < 0){
        close(fd);
        return -1;
      }
    }
    close(fd);
    return 0;
  } else {
    int fd = open(path, O_RDONLY);
    if(fd < 0)
      return -1;
    int got = 0;
    while(got < total){
      int chunk = total - got;
      if(chunk > bs) chunk = bs;
      int n = read(fd, g_fs_rbuf, chunk);
      if(n <= 0){
        close(fd);
        return -1;
      }
      if(g_fs_rbuf[0] != 'M' || g_fs_rbuf[n - 1] != 'M'){
        close(fd);
        return -1;
      }
      got += n;
    }
    close(fd);
    return (got == total) ? 0 : -1;
  }
}

static int
bench_fs_bs_one(const char *tag_w, const char *tag_r, const char *path,
                int total, int bs, int iters)
{
  memset(g_fs_wbuf, 'M', (uint)bs);
  int ok_w = 1;
  mb_start(tag_w, iters, total);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < iters; i++){
    if(fs_rw_pass(path, total, bs, 1) < 0 || unlink(path) < 0){
      ok_w = 0;
      break;
    }
  }
  uint64 nsw = arch_time_ns() - ns0;
  int dtw = uptime() - t0;
  mb_end(tag_w, ok_w, dtw, nsw);

  if(fs_rw_pass(path, total, bs, 1) < 0)
    return 1;

  int ok_r = 1;
  mb_start(tag_r, iters, total);
  t0 = uptime();
  ns0 = arch_time_ns();
  for(int i = 0; i < iters; i++){
    if(fs_rw_pass(path, total, bs, 0) < 0){
      ok_r = 0;
      break;
    }
  }
  uint64 nsr = arch_time_ns() - ns0;
  int dtr = uptime() - t0;
  mb_end(tag_r, ok_r, dtr, nsr);

  unlink(path);
  return (ok_w && ok_r) ? 0 : 1;
}

static int
bench_fs_stat_hot(const char *tag, const char *dir1, const char *dir2, const char *file)
{
  mkdir(dir1);
  mkdir(dir2);
  if(write_probe_file(file, "0123456789ABCDEF") < 0)
    return 1;

  struct stat st;
  int ok = (stat(file, &st) == 0 && st.size == 16); // warm dcache

  mb_start(tag, BENCH_STAT_N, 16);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; ok && i < BENCH_STAT_N; i++){
    if(stat(file, &st) < 0 || st.size != 16){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end(tag, ok, dt, ns_dt);

  unlink(file);
  unlink(dir2);
  unlink(dir1);
  return ok ? 0 : 1;
}

static int
bench_fs_meta(const char *tag, const char *prefix)
{
  char path[64];
  int plen = (int)strlen(prefix);
  int ok = 1;

  mb_start(tag, BENCH_META_N, 64);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < BENCH_META_N; i++){
    memmove(path, prefix, (uint)plen);
    path[plen]     = 'f';
    path[plen + 1] = (char)('0' + (i / 100) % 10);
    path[plen + 2] = (char)('0' + (i / 10) % 10);
    path[plen + 3] = (char)('0' + (i % 10));
    path[plen + 4] = '\0';
    int fd = open(path, O_CREATE | O_WRONLY | O_TRUNC);
    if(fd < 0 || write_all(fd, g_fs_wbuf, 64) < 0){
      if(fd >= 0) close(fd);
      ok = 0;
      break;
    }
    close(fd);
    if(unlink(path) < 0){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end(tag, ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
bench_fs_conc3(const char *tag_seq, const char *tag_conc, int run_seq)
{
  const char *paths[3] = { "/c3_xv6.tmp", "/m_ext2/c3_e.tmp", "/m_fat/C3_F.TMP" };
  const int sizes[3]   = { 192 * 1024, 384 * 1024, 384 * 1024 };
  const int bs = 16384;
  int total_bytes = sizes[0] + sizes[1] + sizes[2];
  memset(g_fs_wbuf, 'M', (uint)bs);

  int fail = 0;
  if(run_seq){
    int ok = 1;
    mb_start(tag_seq, 3, total_bytes);
    int t0 = uptime();
    uint64 ns0 = arch_time_ns();
    for(int w = 0; w < 3; w++){
      if(fs_rw_pass(paths[w], sizes[w], bs, 1) < 0 ||
         fs_rw_pass(paths[w], sizes[w], bs, 0) < 0 ||
         unlink(paths[w]) < 0){
        ok = 0;
        break;
      }
    }
    uint64 ns_dt = arch_time_ns() - ns0;
    int dt = uptime() - t0;
    mb_end(tag_seq, ok, dt, ns_dt);
    if(!ok) fail = 1;
  }

  // Concurrent 3-worker barriered I/O across xv6fs + ext2 + FAT32
  int rdy[2], go[2];
  if(pipe(rdy) < 0 || pipe(go) < 0)
    return 1;
  int pids[3];
  for(int w = 0; w < 3; w++){
    pids[w] = fork();
    if(pids[w] < 0)
      return 1;
    if(pids[w] == 0){
      close(rdy[0]);
      close(go[1]);
      char c = 'R';
      if(write_all(rdy[1], &c, 1) < 0) exit(2);
      if(read_all(go[0], &c, 1) < 0) exit(3);
      close(rdy[1]);
      close(go[0]);
      int wok = (fs_rw_pass(paths[w], sizes[w], bs, 1) == 0 &&
                 fs_rw_pass(paths[w], sizes[w], bs, 0) == 0 &&
                 unlink(paths[w]) == 0);
      exit(wok ? 0 : 1);
    }
  }
  close(rdy[1]);
  close(go[0]);
  char buf[3];
  int ok = (read_all(rdy[0], buf, 3) == 0);
  close(rdy[0]);

  mb_start(tag_conc, 3, total_bytes);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  char g[3] = { 'G', 'G', 'G' };
  if(ok && write_all(go[1], g, 3) < 0)
    ok = 0;
  close(go[1]);
  for(int w = 0; w < 3; w++){
    int st = -1;
    if(wait(&st) < 0 || st != 0)
      ok = 0;
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end(tag_conc, ok, dt, ns_dt);
  return (fail || !ok) ? 1 : 0;
}

static int
run_fs_suite(void)
{
  int fail = 0;
  mkdir("/m_ext2");
  mkdir("/m_fat");
  if(mount("ext2", "/m_ext2", 2) < 0 || mount("fat32", "/m_fat", 3) < 0)
    return 1;

  // Block-size sweep: 512 B, 4 KiB, 16 KiB across all 3 filesystems
  fail |= bench_fs_bs_one("fs_xv6_w_512B",  "fs_xv6_r_512B",  "/bs_x.tmp", 192 * 1024,   512, 2);
  fail |= bench_fs_bs_one("fs_xv6_w_4K",    "fs_xv6_r_4K",    "/bs_x.tmp", 192 * 1024,  4096, 2);
  fail |= bench_fs_bs_one("fs_xv6_w_16K",   "fs_xv6_r_16K",   "/bs_x.tmp", 192 * 1024, 16384, 2);

  fail |= bench_fs_bs_one("fs_ext2_w_512B", "fs_ext2_r_512B", "/m_ext2/bs_e.tmp", 512 * 1024,   512, 2);
  fail |= bench_fs_bs_one("fs_ext2_w_4K",   "fs_ext2_r_4K",   "/m_ext2/bs_e.tmp", 512 * 1024,  4096, 2);
  fail |= bench_fs_bs_one("fs_ext2_w_16K",  "fs_ext2_r_16K",  "/m_ext2/bs_e.tmp", 512 * 1024, 16384, 2);

  fail |= bench_fs_bs_one("fs_fat_w_512B",  "fs_fat_r_512B",  "/m_fat/BS_F.TMP",  512 * 1024,   512, 2);
  fail |= bench_fs_bs_one("fs_fat_w_4K",    "fs_fat_r_4K",    "/m_fat/BS_F.TMP",  512 * 1024,  4096, 2);
  fail |= bench_fs_bs_one("fs_fat_w_16K",   "fs_fat_r_16K",   "/m_fat/BS_F.TMP",  512 * 1024, 16384, 2);

  // Hot-path stat() / dcache lookup
  fail |= bench_fs_stat_hot("fs_stat_xv6",  "/db1",        "/db1/db2",        "/db1/db2/t.dat");
  fail |= bench_fs_stat_hot("fs_stat_ext2", "/m_ext2/db1", "/m_ext2/db1/db2", "/m_ext2/db1/db2/t.dat");

  // Small-file create + write + unlink metadata stress
  memset(g_fs_wbuf, 'M', 64);
  fail |= bench_fs_meta("fs_meta_xv6",  "/");
  fail |= bench_fs_meta("fs_meta_ext2", "/m_ext2/");

  // 3-filesystem sequential vs concurrent mixed I/O
  fail |= bench_fs_conc3("fs_seq3", "fs_conc3", 1);

  umount("/m_ext2");
  umount("/m_fat");
  unlink("/m_ext2");
  unlink("/m_fat");
  return fail;
}

// =========================================================================
// Suite 4: Process Lifecycle & Virtual Memory (COW / Exec) Benchmarks
// =========================================================================

static int
bench_fork_empty(void)
{
  int ok = 1;
  // 1 untimed warmup fork+wait
  int wpid = fork();
  if(wpid < 0)
    return 1;
  if(wpid == 0)
    exit(0);
  int wst = -1;
  if(wait(&wst) != wpid || wst != 0)
    return 1;

  mb_start("proc_fork_empty", BENCH_FORK_EMPTY_N, 0);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < BENCH_FORK_EMPTY_N; i++){
    int pid = fork();
    if(pid < 0){
      ok = 0;
      break;
    }
    if(pid == 0)
      exit(0);
    int st = -1;
    if(wait(&st) != pid || st != 0){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("proc_fork_empty", ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
bench_fork_cow4m(void)
{
  char *mem = sbrk(COW_HEAP_BYTES);
  if(mem == SBRK_ERROR)
    return 1;
  for(int off = 0; off < COW_HEAP_BYTES; off += 4096)
    mem[off] = (char)((off >> 12) & 0x7f);

  int ok = 1;
  mb_start("proc_fork_cow4m", BENCH_FORK_COW_N, COW_HEAP_BYTES);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < BENCH_FORK_COW_N; i++){
    int pid = fork();
    if(pid < 0){
      ok = 0;
      break;
    }
    if(pid == 0){
      // Verify 4 scattered pages and trigger 1 private COW write fault.
      int sum = mem[0] + mem[1024 * 1024] + mem[2 * 1024 * 1024] + mem[3 * 1024 * 1024];
      mem[4096] = (char)(sum ^ 0x55);
      exit((mem[4096] == (char)(sum ^ 0x55)) ? 0 : 1);
    }
    int st = -1;
    if(wait(&st) != pid || st != 0){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  // Confirm parent page remained untouched by child's COW write (outside timed loop).
  if(mem[4096] != 1)
    ok = 0;
  mb_end("proc_fork_cow4m", ok, dt, ns_dt);

  sbrk(-COW_HEAP_BYTES);
  return ok ? 0 : 1;
}

static int
bench_fork_exec(void)
{
  char *argv[3] = { "microbench", "noop", 0 };
  // 1 untimed warmup fork+exec so ELF blocks are identically cached across groups.
  int wpid = fork();
  if(wpid < 0)
    return 1;
  if(wpid == 0){
    exec("microbench", argv);
    exit(99);
  }
  int wst = -1;
  if(wait(&wst) != wpid || wst != 0)
    return 1;

  int ok = 1;
  mb_start("proc_fork_exec", BENCH_FORK_EXEC_N, 0);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < BENCH_FORK_EXEC_N; i++){
    int pid = fork();
    if(pid < 0){
      ok = 0;
      break;
    }
    if(pid == 0){
      exec("microbench", argv);
      exit(99);
    }
    int st = -1;
    if(wait(&st) != pid || st != 0){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("proc_fork_exec", ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
run_proc_suite(void)
{
  int fail = 0;
  fail |= bench_fork_empty();
  fail |= bench_fork_cow4m();
  fail |= bench_fork_exec();
  return fail;
}

// =========================================================================
// Suite 5: SMP Multi-Core Scaling Benchmarks (run across CPUS=1, 2, 3, 4)
// =========================================================================

#ifndef MB_MONOLITHIC
static int
bench_smp_ipc4(void)
{
  int rdy[2], go[2];
  if(pipe(rdy) < 0 || pipe(go) < 0)
    return 1;

  int total_ops = BENCH_SMP_IPC_W * BENCH_SMP_IPC_N;
  int pids[BENCH_SMP_IPC_W];

  for(int w = 0; w < BENCH_SMP_IPC_W; w++){
    pids[w] = fork();
    if(pids[w] < 0)
      return 1;
    if(pids[w] == 0){
      close(rdy[0]);
      close(go[1]);

      int ep = ipc_ep_create();
      if(ep < 0) exit(1);
      int cli_cap = ipc_cap_mint(ep, CAP_W, (uint64)(w + 1));
      struct cap_grant_spec spec = { ep, CAP_R, 0 };
      int srv_r = -1;
      int spid = fork_with_caps(&spec, 1, &srv_r);
      if(spid == 0){
        close(rdy[1]);
        close(go[0]);
        struct ipc_msg msg;
        struct ipc_reply_msg rep;
        memset(&rep, 0, sizeof(rep));
        uint64 prev = 0;
        for(int i = 0; i < BENCH_SMP_IPC_N + 1; i++){
          if(ipc_reply_recv(srv_r, prev, prev ? &rep : 0, &msg) != EIPC_OK ||
             msg.type != IPC_MSG_REQUEST)
            exit(1);
          rep.status = EIPC_OK;
          rep.data[0] = msg.req.data[0] + 1;
          prev = msg.req.rcvid;
        }
        ipc_reply(prev, &rep);
        ipc_close(srv_r);
        exit(0);
      }
      ipc_close(ep);
      if(spid < 0) exit(2);

      // Warmup so server is parked before barrier.
      struct ipc_request_msg req;
      struct ipc_reply_msg resp;
      memset(&req, 0, sizeof(req));
      memset(&resp, 0, sizeof(resp));
      if(ipc_call(cli_cap, &req, &resp) != EIPC_OK) exit(3);

      char c = 'R';
      if(write_all(rdy[1], &c, 1) < 0) exit(4);
      if(read_all(go[0], &c, 1) < 0) exit(5);
      close(rdy[1]);
      close(go[0]);

      int wok = 1;
      for(int i = 0; i < BENCH_SMP_IPC_N; i++){
        req.data[0] = (uint64)i;
        if(ipc_call(cli_cap, &req, &resp) != EIPC_OK ||
           resp.data[0] != (uint64)(i + 1)){
          wok = 0;
          break;
        }
      }
      ipc_close(cli_cap);
      int sst = -1;
      wait(&sst);
      exit((wok && sst == 0) ? 0 : 6);
    }
  }

  close(rdy[1]);
  close(go[0]);
  char rbuf[BENCH_SMP_IPC_W];
  int ok = (read_all(rdy[0], rbuf, BENCH_SMP_IPC_W) == 0);
  close(rdy[0]);

  mb_start("smp_ipc4", total_ops, BENCH_SMP_IPC_W);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  char gbuf[BENCH_SMP_IPC_W];
  memset(gbuf, 'G', sizeof(gbuf));
  if(ok && write_all(go[1], gbuf, BENCH_SMP_IPC_W) < 0)
    ok = 0;
  close(go[1]);

  for(int w = 0; w < BENCH_SMP_IPC_W; w++){
    int st = -1;
    if(wait(&st) < 0 || st != 0)
      ok = 0;
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("smp_ipc4", ok, dt, ns_dt);
  return ok ? 0 : 1;
}
#endif

static int
bench_smp_pipe4(void)
{
  int rdy[2], go[2];
  if(pipe(rdy) < 0 || pipe(go) < 0)
    return 1;

  int total_ops = BENCH_SMP_IPC_W * BENCH_SMP_PIPE_N;
  int pids[BENCH_SMP_IPC_W];

  for(int w = 0; w < BENCH_SMP_IPC_W; w++){
    pids[w] = fork();
    if(pids[w] < 0)
      return 1;
    if(pids[w] == 0){
      close(rdy[0]);
      close(go[1]);

      int p2c[2], c2p[2];
      if(pipe(p2c) < 0 || pipe(c2p) < 0)
        exit(1);
      int spid = fork();
      if(spid < 0)
        exit(2);
      if(spid == 0){
        close(rdy[1]);
        close(go[0]);
        close(p2c[1]);
        close(c2p[0]);
        uint64 rbuf[PIPE_RTT_REQ_BYTES / sizeof(uint64)];
        uint64 wbuf[PIPE_RTT_REP_BYTES / sizeof(uint64)];
        memset(wbuf, 0, sizeof(wbuf));
        for(int i = 0; i < BENCH_SMP_PIPE_N + 1; i++){
          if(read_all(p2c[0], rbuf, PIPE_RTT_REQ_BYTES) < 0)
            exit(1);
          wbuf[0] = rbuf[0] + 1;
          if(write_all(c2p[1], wbuf, PIPE_RTT_REP_BYTES) < 0)
            exit(1);
        }
        close(p2c[0]);
        close(c2p[1]);
        exit(0);
      }

      close(p2c[0]);
      close(c2p[1]);
      uint64 wbuf[PIPE_RTT_REQ_BYTES / sizeof(uint64)];
      uint64 rbuf[PIPE_RTT_REP_BYTES / sizeof(uint64)];
      memset(wbuf, 0, sizeof(wbuf));
      memset(rbuf, 0, sizeof(rbuf));
      if(write_all(p2c[1], wbuf, PIPE_RTT_REQ_BYTES) < 0 ||
         read_all(c2p[0], rbuf, PIPE_RTT_REP_BYTES) < 0)
        exit(3);

      char c = 'R';
      if(write_all(rdy[1], &c, 1) < 0) exit(4);
      if(read_all(go[0], &c, 1) < 0) exit(5);
      close(rdy[1]);
      close(go[0]);

      int wok = 1;
      for(int i = 0; i < BENCH_SMP_PIPE_N; i++){
        wbuf[0] = (uint64)i;
        if(write_all(p2c[1], wbuf, PIPE_RTT_REQ_BYTES) < 0 ||
           read_all(c2p[0], rbuf, PIPE_RTT_REP_BYTES) < 0 ||
           rbuf[0] != (uint64)(i + 1)){
          wok = 0;
          break;
        }
      }
      close(p2c[1]);
      close(c2p[0]);
      int sst = -1;
      wait(&sst);
      exit((wok && sst == 0) ? 0 : 6);
    }
  }

  close(rdy[1]);
  close(go[0]);
  char rbuf[BENCH_SMP_IPC_W];
  int ok = (read_all(rdy[0], rbuf, BENCH_SMP_IPC_W) == 0);
  close(rdy[0]);

  mb_start("smp_pipe4", total_ops, BENCH_SMP_IPC_W);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  char gbuf[BENCH_SMP_IPC_W];
  memset(gbuf, 'G', sizeof(gbuf));
  if(ok && write_all(go[1], gbuf, BENCH_SMP_IPC_W) < 0)
    ok = 0;
  close(go[1]);

  for(int w = 0; w < BENCH_SMP_IPC_W; w++){
    int st = -1;
    if(wait(&st) < 0 || st != 0)
      ok = 0;
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("smp_pipe4", ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
run_smp_suite(void)
{
  int fail = 0;
#ifndef MB_MONOLITHIC
  fail |= bench_smp_ipc4();
#endif
  fail |= bench_smp_pipe4();

  mkdir("/m_ext2");
  mkdir("/m_fat");
  if(mount("ext2", "/m_ext2", 2) < 0 || mount("fat32", "/m_fat", 3) < 0)
    return 1;
  fail |= bench_fs_conc3("smp_fs_seq3", "smp_fs_conc3", 0);
  umount("/m_ext2");
  umount("/m_fat");
  unlink("/m_ext2");
  unlink("/m_fat");
  return fail;
}

// =========================================================================
// Suite 6: Microkernel Isolation Tax Ladder & Controlled Cache/Disk Sweep
// =========================================================================

static int
bench_tax_vfs_fstat(void)
{
  struct stat st;
  int ok = (fstat(1, &st) == 0);
  mb_start("tax_1hop_vfs_fstat", TAX_FSTAT_VFS_N, (int)sizeof(st));
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; ok && i < TAX_FSTAT_VFS_N; i++){
    if(fstat(1, &st) < 0){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("tax_1hop_vfs_fstat", ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
bench_tax_dupclose(void)
{
  int ok = 1;
  int wfd = dup(1);
  if(wfd < 0 || close(wfd) < 0)
    return 1;
  mb_start("tax_1hop_dupclose", TAX_DUPCLOSE_N, 0);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < TAX_DUPCLOSE_N; i++){
    int fd = dup(1);
    if(fd < 0 || close(fd) < 0){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("tax_1hop_dupclose", ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
bench_tax_fs_fstat(const char *path)
{
  int fd = open(path, O_RDONLY);
  if(fd < 0)
    return 1;
  struct stat st;
  int ok = (fstat(fd, &st) == 0 && st.size == TAX_HOT_BYTES);
  mb_start("tax_2hop_fs_fstat", TAX_FSTAT_FS_N, (int)sizeof(st));
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; ok && i < TAX_FSTAT_FS_N; i++){
    if(fstat(fd, &st) < 0 || st.size != TAX_HOT_BYTES){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("tax_2hop_fs_fstat", ok, dt, ns_dt);
  close(fd);
  return ok ? 0 : 1;
}

static int
bench_tax_openclose(const char *path)
{
  // Warm dcache/bcache once before timing.
  int wfd = open(path, O_RDONLY);
  if(wfd < 0)
    return 1;
  close(wfd);

  int ok = 1;
  mb_start("tax_openclose", TAX_OPENCLOSE_N, 0);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < TAX_OPENCLOSE_N; i++){
    int fd = open(path, O_RDONLY);
    if(fd < 0 || close(fd) < 0){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end("tax_openclose", ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
bench_tax_read_sweep(const char *tag, const char *path, int total, int bs, int passes)
{
  int ok = 1;
  mb_start(tag, passes, total);
  int t0 = uptime();
  uint64 ns0 = arch_time_ns();
  for(int i = 0; i < passes; i++){
    if(fs_rw_pass(path, total, bs, 0) < 0){
      ok = 0;
      break;
    }
  }
  uint64 ns_dt = arch_time_ns() - ns0;
  int dt = uptime() - t0;
  mb_end(tag, ok, dt, ns_dt);
  return ok ? 0 : 1;
}

static int
run_tax_suite(void)
{
  int fail = 0;

  // 0-hop & 1-hop baseline primitives
  fail |= bench_syscall_getpid();
#ifndef MB_MONOLITHIC
  fail |= bench_ipc_rtt();
#endif
  fail |= bench_tax_vfs_fstat();
  fail |= bench_tax_dupclose();
  fail |= bench_pipe_rtt();

  // Prepare 48 KiB hot-cached file (50 blocks < 62 NBUF in Group A & 128 in Group B/C)
  memset(g_fs_wbuf, 'M', MAX_FS_BS);
  if(fs_rw_pass("/tx_hot.dat", TAX_HOT_BYTES, MAX_FS_BS, 1) < 0)
    return 1;
  if(fs_rw_pass("/tx_hot.dat", TAX_HOT_BYTES, 4096, 0) < 0){
    unlink("/tx_hot.dat");
    return 1;
  }

  // 2-hop FS metadata & 1-hop cached open+close
  fail |= bench_tax_fs_fstat("/tx_hot.dat");
  fail |= bench_tax_openclose("/tx_hot.dat");
  fail |= bench_fs_stat_hot("tax_2hop_stat_hit", "/txd1", "/txd1/txd2", "/txd1/txd2/f.dat");

  // Re-warm 48 KiB file after stat_hot touched /txd1 blocks, then run 100% bcache-hit sweep
  if(fs_rw_pass("/tx_hot.dat", TAX_HOT_BYTES, 4096, 0) < 0)
    fail = 1;
  fail |= bench_tax_read_sweep("tax_hot_r_64B",  "/tx_hot.dat", TAX_HOT_BYTES,    64,   4);
  fail |= bench_tax_read_sweep("tax_hot_r_512B", "/tx_hot.dat", TAX_HOT_BYTES,   512,  16);
  fail |= bench_tax_read_sweep("tax_hot_r_4K",   "/tx_hot.dat", TAX_HOT_BYTES,  4096,  64);
  fail |= bench_tax_read_sweep("tax_hot_r_16K",  "/tx_hot.dat", TAX_HOT_BYTES, 16384, 128);
  unlink("/tx_hot.dat");

  // 3-hop cold disk read: 192 KiB file (> 62 & > 128 NBUF -> 0% cache hit on sequential pass).
  // 1 KiB chunk disables lookahead prefetch (pure 3-hop single-block disk I/O);
  // 16 KiB chunk amortizes IPC 16x and activates 16-block / async lookahead prefetch.
  if(fs_rw_pass("/tx_cold.dat", TAX_COLD_BYTES, MAX_FS_BS, 1) < 0)
    return 1;
  fail |= bench_tax_read_sweep("tax_cold_r_1K",  "/tx_cold.dat", TAX_COLD_BYTES,  1024, 2);
  fail |= bench_tax_read_sweep("tax_cold_r_16K", "/tx_cold.dat", TAX_COLD_BYTES, 16384, 2);
  unlink("/tx_cold.dat");

  return fail;
}

int
main(int argc, char *argv[])
{
  if(argc > 1 && strcmp(argv[1], "noop") == 0)
    exit(0);

  arch_time_init();

  const char *mode = (argc > 1) ? argv[1] : "ipc";
  int fail = 0;

  if(strcmp(mode, "ipc") == 0){
    fail |= run_ipc_suite();
#ifndef MB_MONOLITHIC
  } else if(strcmp(mode, "mttr") == 0){
    fail |= run_mttr_suite();
  } else if(strcmp(mode, "mttr_one") == 0){
    if(argc < 3){
      printf("usage: microbench mttr_one <consoled|timerd|uartd|virtio_diskd|xv6fsd|vfsd|ext2d|fat32d|avalanche>\n");
      exit(1);
    }
    fail |= run_mttr_one(argv[2]);
  } else if(strcmp(mode, "mttr_avalanche") == 0){
    fail |= run_mttr_avalanche();
#endif
  } else if(strcmp(mode, "fs") == 0){
    fail |= run_fs_suite();
  } else if(strcmp(mode, "proc") == 0){
    fail |= run_proc_suite();
  } else if(strcmp(mode, "smp") == 0){
    fail |= run_smp_suite();
  } else if(strcmp(mode, "tax") == 0){
    fail |= run_tax_suite();
  } else {
    printf("usage: microbench [ipc|mttr|mttr_one <svc>|mttr_avalanche|fs|proc|smp|tax|noop]\n");
    exit(1);
  }

  printf("[MB] SUITE %s ok=%d\n", mode, fail == 0 ? 1 : 0);
  exit(fail ? 1 : 0);
}
