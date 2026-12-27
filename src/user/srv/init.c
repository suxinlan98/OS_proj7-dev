// init: Non-blocking event-driven root capability supervisor (PID 1).
// Cold-spawns and supervises the 9 resident microkernel services from a
// declarative least-privilege manifest table, reaps exited services directly
// from its per-supervisor kernel dead_queue via proc_reap(), serves the
// read-only service directory (SRV_OP_FINDPID / SRV_OP_LIST), handles
// fault-isolated service recovery with async readiness probing, linear
// backoff, and crash-loop circuit breaking, reaps exited/orphaned user
// children via procd's exit doorbell + wait_nohang(), and maintains the
// interactive shell session.

#include "kernel/include/types.h"
#include "include/stat.h"
#include "kernel/include/param.h"
#include "include/fs_param.h"
#include "include/fs.h"
#include "include/file.h"
#include "include/fcntl.h"
#include "kernel/include/ipc.h"
#include "kernel/include/devdrv.h"
#include "kernel/include/syscall.h"
#include "abi/pm_abi.h"
#include "abi/srv_abi.h"
#include "abi/timer_abi.h"
#include "abi/uart_abi.h"
#include "abi/console_abi.h"
#include "abi/vfs_abi.h"
#include "abi/blk_abi.h"
#include "abi/fs_abi.h"
#include "user/lib/user.h"
#include "user/srv/init_loader.h"

enum svc_id {
  SVC_PROC = 0,
  SVC_TIMER,
  SVC_UART,
  SVC_CONSOLE,
  SVC_BLK,
  SVC_XV6FS,
  SVC_EXT2,
  SVC_FAT32,
  SVC_VFS,
  SVC_COUNT
};

// Supervision states:
//   CLOSED  - endpoint permanently closed (circuit-broken or missing dep)
//   DOWN    - exited/unstarted, awaiting dependencies or restart backoff
//   PROBING - process resumed, async ping in flight with timeout
//   READY   - ping-verified live service
enum svc_state {
  SVC_CLOSED = 0,
  SVC_DOWN,
  SVC_PROBING,
  SVC_READY,
};

#define SVC_BIT(id)              (1U << (id))
#define SVC_MAX_TMPL_CAPS        5
#define SVC_INT_BUFSZ            12

// Strict process-bound DAG dependency topology tiers enforced by kernel IPC truncation:
//   untiered (init / sh / ordinary user apps == PROC_TIER_FREE == 0; user sub-tiers 1..99)
//   -> procd (105)
//   -> vfsd (110)
//      |-> consoled (120) -> uartd (130)
//      \-> {xv6fsd, ext2d, fat32d} (120) -> virtio_diskd (130)
//   -> timerd (135, leaf timer service callable from every tier 0..130)
#define SVC_TIER_PROC            105
#define SVC_TIER_VFS             110
#define SVC_TIER_FS              120
#define SVC_TIER_CONSOLE         120
#define SVC_TIER_DRV             130
#define SVC_TIER_TIMER           135

#define SVC_RAPID_WINDOW_TICKS   50U
#define SVC_MAX_RAPID_RESTARTS   5
#define SVC_PROBE_TIMEOUT_TICKS  50U
#define INIT_TIMER_MAX_STEP      2U

#define CAP_TMPL_OPT             (1U << 0) // omit if target endpoint was closed
#define CAP_TMPL_VFS_EPOCH       (1U << 1) // stamp monotonic vfs_client_epoch badge
#define CAP_TMPL_INIT_EP         (1U << 2) // grant from init_master_ep instead of svc_eps[]

#define SVC_FLAG_GRANT_PM        (1U << 0) // grant SYSCALL_MASK_TASK | SYSCALL_MASK_PM + non-restartable TCB
#define SVC_FLAG_PASS_DEV_ARG    (1U << 1) // pass decimal dev_id as argv[1]
#define SVC_FLAG_STDIO_DEP       (1U << 2) // reopen init stdio once console stack recovers
#define SVC_FLAG_GRANT_TIMER     (1U << 3) // grant exclusive SYSCALL_MASK_TIMER authority

struct svc_cap_tmpl {
  const char *name;
  enum svc_id ep_id;
  uint32      rights;
  uint32      flags;
  uint64      badge;
};

struct svc_manifest {
  const char         *name;
  int                 tier;
  int                 dev_id;
  uint32              flags;
  uint64              ping_op;
  uint32              open_deps;
  uint32              ready_deps;
  enum svc_id         notify_svc;
  uint64              down_notify;
  uint64              restart_notify;
  int                 ncaps;
  struct svc_cap_tmpl caps[SVC_MAX_TMPL_CAPS];
};

// Declarative microkernel service topology & capability manifest.
static const struct svc_manifest svcs[SVC_COUNT] = {
  [SVC_PROC] = {
    .name       = "procd",
    .tier       = SVC_TIER_PROC,
    .flags      = SVC_FLAG_GRANT_PM,
    .ping_op    = PM_OP_PING,
    .open_deps  = SVC_BIT(SVC_VFS),
    .ncaps      = 3,
    .caps       = {
      { CAP_NAME_SELF, SVC_PROC, CAP_R, 0,                0 },
      { CAP_NAME_VFSD, SVC_VFS,  CAP_W, 0,                VFS_BADGE_PM },
      { CAP_NAME_INIT, 0,        CAP_N, CAP_TMPL_INIT_EP, 0 },
    },
  },
  [SVC_TIMER] = {
    .name    = "timerd",
    .tier    = SVC_TIER_TIMER,
    .flags   = SVC_FLAG_GRANT_TIMER,
    .ping_op = TIMER_OP_PING,
    .ncaps   = 1,
    .caps    = {
      { CAP_NAME_SELF, SVC_TIMER, CAP_R, 0, 0 },
    },
  },
  [SVC_UART] = {
    .name           = "uartd",
    .tier           = SVC_TIER_DRV,
    .dev_id         = DEV_ID_UART0,
    .flags          = SVC_FLAG_STDIO_DEP,
    .ping_op        = UART_OP_PING,
    .open_deps      = SVC_BIT(SVC_CONSOLE),
    .notify_svc     = SVC_CONSOLE,
    .down_notify    = CONSOLE_NOTIFY_UART_DOWN,
    .restart_notify = CONSOLE_NOTIFY_UART_RESTART,
    .ncaps          = 2,
    .caps           = {
      { CAP_NAME_SELF,     SVC_UART,    CAP_R, 0, 0 },
      { CAP_NAME_CONSOLED, SVC_CONSOLE, CAP_N, 0, 0 },
    },
  },
  [SVC_CONSOLE] = {
    .name           = "consoled",
    .tier           = SVC_TIER_CONSOLE,
    .flags          = SVC_FLAG_STDIO_DEP,
    .ping_op        = CONSOLE_OP_PING,
    .open_deps      = SVC_BIT(SVC_UART),
    .ready_deps     = SVC_BIT(SVC_UART),
    .notify_svc     = SVC_VFS,
    .down_notify    = VFS_NOTIFY_CONSOLE_DOWN,
    .restart_notify = VFS_NOTIFY_CONSOLE_RESTART,
    .ncaps          = 2,
    .caps           = {
      { CAP_NAME_SELF,  SVC_CONSOLE, CAP_R, 0, 0 },
      { CAP_NAME_UARTD, SVC_UART,    CAP_W, 0, 0 },
    },
  },
  [SVC_BLK] = {
    .name    = "virtio_diskd",
    .tier    = SVC_TIER_DRV,
    .dev_id  = DEV_ID_BLK0,
    .flags   = SVC_FLAG_PASS_DEV_ARG,
    .ping_op = BLK_OP_PING,
    .ncaps   = 1,
    .caps    = {
      { CAP_NAME_SELF, SVC_BLK, CAP_R, 0, 0 },
    },
  },
  [SVC_XV6FS] = {
    .name           = "xv6fsd",
    .tier           = SVC_TIER_FS,
    .flags          = SVC_FLAG_STDIO_DEP,
    .ping_op        = FS_OP_PING,
    .open_deps      = SVC_BIT(SVC_BLK),
    .ready_deps     = SVC_BIT(SVC_BLK),
    .notify_svc     = SVC_VFS,
    .down_notify    = VFS_NOTIFY_ROOT_DOWN,
    .restart_notify = VFS_NOTIFY_ROOT_RESTART,
    .ncaps          = 2,
    .caps           = {
      { CAP_NAME_SELF, SVC_XV6FS, CAP_R, 0, 0 },
      { CAP_NAME_BLKD, SVC_BLK,   CAP_W, 0, BLK_SLICE_BADGE(0, FSSIZE) },
    },
  },
  [SVC_EXT2] = {
    .name           = "ext2d",
    .tier           = SVC_TIER_FS,
    .ping_op        = FS_OP_PING,
    .open_deps      = SVC_BIT(SVC_BLK),
    .ready_deps     = SVC_BIT(SVC_BLK),
    .notify_svc     = SVC_VFS,
    .down_notify    = VFS_NOTIFY_EXT2_DOWN,
    .restart_notify = VFS_NOTIFY_EXT2_RESTART,
    .ncaps          = 2,
    .caps           = {
      { CAP_NAME_SELF, SVC_EXT2, CAP_R, 0, 0 },
      { CAP_NAME_BLKD, SVC_BLK,  CAP_W, 0, BLK_SLICE_BADGE(FSSIZE, EXT2SIZE) },
    },
  },
  [SVC_FAT32] = {
    .name           = "fat32d",
    .tier           = SVC_TIER_FS,
    .ping_op        = FS_OP_PING,
    .open_deps      = SVC_BIT(SVC_BLK),
    .ready_deps     = SVC_BIT(SVC_BLK),
    .notify_svc     = SVC_VFS,
    .down_notify    = VFS_NOTIFY_FAT32_DOWN,
    .restart_notify = VFS_NOTIFY_FAT32_RESTART,
    .ncaps          = 2,
    .caps           = {
      { CAP_NAME_SELF, SVC_FAT32, CAP_R, 0, 0 },
      { CAP_NAME_BLKD, SVC_BLK,   CAP_W, 0, BLK_SLICE_BADGE(FAT32START, 0) },
    },
  },
  [SVC_VFS] = {
    .name       = "vfsd",
    .tier       = SVC_TIER_VFS,
    .flags      = SVC_FLAG_STDIO_DEP,
    .ping_op    = VFS_OP_PING,
    .open_deps  = SVC_BIT(SVC_CONSOLE) | SVC_BIT(SVC_XV6FS),
    .ready_deps = SVC_BIT(SVC_CONSOLE) | SVC_BIT(SVC_XV6FS) |
                  SVC_BIT(SVC_EXT2)    | SVC_BIT(SVC_FAT32),
    .ncaps      = 5,
    .caps       = {
      { CAP_NAME_SELF,     SVC_VFS,     CAP_R, 0, 0 },
      { CAP_NAME_CONSOLED, SVC_CONSOLE, CAP_W, 0, 0 },
      { CAP_NAME_XV6FSD,   SVC_XV6FS,   CAP_W, CAP_TMPL_VFS_EPOCH, 0 },
      { CAP_NAME_EXT2D,    SVC_EXT2,    CAP_W, CAP_TMPL_OPT | CAP_TMPL_VFS_EPOCH, 0 },
      { CAP_NAME_FAT32D,   SVC_FAT32,   CAP_W, CAP_TMPL_OPT | CAP_TMPL_VFS_EPOCH, 0 },
    },
  },
};

// Master endpoint capabilities retained privately by init for crash recovery.
// Never inherited by sh or ordinary user processes.
static int            svc_eps[SVC_COUNT];
static int            svc_pids[SVC_COUNT];
static enum svc_state svc_state[SVC_COUNT];
static uint           svc_last_restart[SVC_COUNT];
static int            svc_crash_streak[SVC_COUNT];
static int            svc_has_due[SVC_COUNT];
static uint           svc_due_tick[SVC_COUNT];
static uint64         svc_probe_cookie[SVC_COUNT];
static int            dev_irqs[NDEV_ID];

static int            init_master_ep = -1;
static int            init_recv_cap = -1;
static int            procd_cli_cap = -1;
static int            timerd_cli_cap = -1;
static int            vfs_cli_cap = -1;

static int            sh_pid = -1;
static int            sh_ever_spawned;
static uint           sh_last_spawn;
static int            sh_has_due;
static uint           sh_due_tick;
static int            user_exit_pending;

static struct pm_proc_info srv_list_scratch[1 + SVC_COUNT];

static uint64         vfs_client_epoch;
static uint64         init_cookie_seq;
static int            timer_inflight_cnt;
static int            timer_has_target;
static uint           timer_target_tick;
static uint64         timer_latest_cookie;
static int            init_stdio_ok;
static char          *sh_argv[] = { "sh", 0 };

static inline int
tick_reached(uint now, uint target)
{
  return (int)(now - target) >= 0;
}

static inline int
tick_before(uint a, uint b)
{
  return (int)(a - b) < 0;
}

// ---- Time, cookie, and notification helpers ----

// Async cookie: bit 0 == 0 for timer sleeps, bit 0 == 1 for probes (svc_id in bits 1..7).
static uint64
alloc_timer_cookie(void)
{
  uint64 seq = ++init_cookie_seq;
  if(seq == 0)
    seq = ++init_cookie_seq;
  return (seq << 8);
}

static uint64
alloc_probe_cookie(enum svc_id id)
{
  uint64 seq = ++init_cookie_seq;
  if(seq == 0)
    seq = ++init_cookie_seq;
  return (seq << 8) | (((uint64)id & 0x7fULL) << 1) | 1ULL;
}

static void
fmt_int(int val, char *buf)
{
  char tmp[SVC_INT_BUFSZ];
  int n = 0;
  if(val <= 0){
    buf[0] = '0';
    buf[1] = '\0';
    return;
  }
  while(val > 0){
    tmp[n++] = '0' + (val % 10);
    val /= 10;
  }
  for(int i = 0; i < n; i++)
    buf[i] = tmp[n - 1 - i];
  buf[n] = '\0';
}

static int
console_alive(void)
{
  return svc_eps[SVC_VFS] >= 0 && svc_state[SVC_VFS] == SVC_READY &&
         svc_eps[SVC_CONSOLE] >= 0 && svc_state[SVC_CONSOLE] == SVC_READY &&
         svc_eps[SVC_UART] >= 0 && svc_state[SVC_UART] == SVC_READY;
}

static void
notify_service(enum svc_id target, uint64 bits)
{
  if(bits == 0 || (uint)target >= SVC_COUNT ||
     svc_eps[target] < 0 || svc_state[target] != SVC_READY)
    return;
  int ncap = ipc_cap_mint(svc_eps[target], CAP_N, 0);
  if(ncap >= 0){
    ipc_notify(ncap, bits);
    ipc_close(ncap);
  }
}

// Permanently close master ep (clients see EIPC_DEAD) and notify dependent.
static void
close_svc_endpoint(enum svc_id id)
{
  int was_ready = (svc_state[id] == SVC_READY);
  if(svc_eps[id] >= 0){
    ipc_close(svc_eps[id]);
    svc_eps[id] = -1;
  }
  svc_pids[id] = -1;
  svc_state[id] = SVC_CLOSED;
  svc_has_due[id] = 0;
  svc_probe_cookie[id] = 0;
  if(id == SVC_VFS)
    init_stdio_ok = 0;
  if(was_ready && svcs[id].down_notify != 0)
    notify_service(svcs[id].notify_svc, svcs[id].down_notify);
}

// ---- Process exit reaping & crash accounting ----

static void
note_user_child_exit(int wpid)
{
  if(wpid <= 0)
    return;
  if(wpid == sh_pid){
    sh_pid = -1;
    uint now = (uint)uptime();
    if(sh_ever_spawned && (now - sh_last_spawn) < 2U){
      sh_has_due = 1;
      sh_due_tick = now + 2U;
    } else {
      sh_has_due = 0;
    }
  }
}

_Static_assert(SVC_COUNT <= 32, "SVC_BIT masks must fit in uint32");

static int
service_deps_ready(enum svc_id id);

static int
reap_service_exits(void)
{
  int reaped = 0;
  uint32 reaped_mask = 0;
  uint32 was_ready_mask = 0;
  struct proc_exit_event evs[SVC_COUNT];
  int n;

  // Phase 1: Drain proc_reap completely and transition every exited service
  // in the batch to SVC_DOWN before evaluating dependency readiness or
  // sending down_notify.
  while((n = proc_reap(evs, SVC_COUNT)) > 0){
    for(int k = 0; k < n; k++){
      int wpid = evs[k].pid;
      reaped++;
      if(wpid <= 0)
        continue;
      for(int id = 0; id < SVC_COUNT; id++){
        if(svc_pids[id] > 0 && svc_pids[id] == wpid){
          int was_ready = (svc_state[id] == SVC_READY);
          svc_pids[id] = -1;
          svc_probe_cookie[id] = 0;
          if(id == SVC_VFS)
            init_stdio_ok = 0;
          if(id == SVC_TIMER)
            timer_has_target = 0;
          if(svc_state[id] != SVC_CLOSED && svc_eps[id] >= 0){
            svc_state[id] = SVC_DOWN;
            reaped_mask |= SVC_BIT(id);
            if(was_ready)
              was_ready_mask |= SVC_BIT(id);
          }
          break;
        }
      }
    }
  }

  if(reaped_mask == 0)
    return reaped;

  // Notify dependents of READY->DOWN transitions only after the whole batch updates.
  for(int id = 0; id < SVC_COUNT; id++){
    if((was_ready_mask & SVC_BIT(id)) && svcs[id].down_notify != 0)
      notify_service(svcs[id].notify_svc, svcs[id].down_notify);
  }

  // Phase 2: Charge svc_crash_streak and set linear backoff ONLY when
  // was_ready || service_deps_ready(id). If a SVC_PROBING service (!was_ready)
  // exited while a lower ready_deps dependency is down/probing, do not charge
  // its crash streak and leave svc_has_due[id] = 0 so multi-layer avalanche
  // restarts never false-trip SVC_MAX_RAPID_RESTARTS.
  uint now = (uint)uptime();
  for(int id = 0; id < SVC_COUNT; id++){
    if((reaped_mask & SVC_BIT(id)) == 0)
      continue;

    int was_ready = (was_ready_mask & SVC_BIT(id)) != 0;
    if(!was_ready && !service_deps_ready((enum svc_id)id)){
      svc_has_due[id] = 0;
      continue;
    }

    if(svc_crash_streak[id] > 0 &&
       (now - svc_last_restart[id]) < SVC_RAPID_WINDOW_TICKS){
      svc_crash_streak[id]++;
    } else {
      svc_crash_streak[id] = 1;
    }
    svc_last_restart[id] = now;

    // Linear backoff on repeat crashes, except timerd (drives init's own timers).
    if(id != SVC_TIMER &&
       svc_crash_streak[id] > 1 &&
       svc_crash_streak[id] <= SVC_MAX_RAPID_RESTARTS){
      uint backoff = (uint)(svc_crash_streak[id] - 1) * 2U;
      svc_has_due[id] = 1;
      svc_due_tick[id] = now + backoff;
    } else {
      svc_has_due[id] = 0;
    }
  }

  return reaped;
}

static int
reap_user_zombies(void)
{
  if(!user_exit_pending || svc_state[SVC_PROC] != SVC_READY)
    return 0;
  int reaped = 0;
  int wpid;
  while((wpid = wait_nohang((int *)0)) > 0){
    note_user_child_exit(wpid);
    reaped++;
  }
  user_exit_pending = 0;
  return reaped;
}

static void
srv_strcopy(char *dst, const char *src, uint max)
{
  if(max == 0)
    return;
  uint i = 0;
  while(i + 1 < max && src[i] != '\0'){
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
}

// Adaptive chunk halving avoids faulting past page ends for short names.
static int
read_srv_cstr_grant(const struct ipc_request_msg *req, char *dst, uint32 cap_len)
{
  if((req->grant_flags[0] & IPC_GRANT_R) == 0 ||
     req->grant_len[0] == 0 || cap_len == 0)
    return -1;
  uint32 max_len = (req->grant_len[0] < cap_len) ? req->grant_len[0] : cap_len;
  uint32 off = 0;
  uint32 step = 16;
  while(off < max_len){
    uint32 ask = max_len - off;
    if(ask > step)
      ask = step;
    if(ipc_grant_read(req->rcvid, 0, dst + off, off, ask) == EIPC_OK){
      for(uint32 i = 0; i < ask; i++){
        if(dst[off + i] == '\0')
          return 0;
      }
      off += ask;
    } else {
      if(ask == 1)
        return -1;
      step = ask >> 1;
    }
  }
  return -1;
}

// Restricted to callers holding SRV_BADGE_QUERY.
static void
handle_srv_query(const struct ipc_request_msg *req)
{
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));

  if(req->badge != SRV_BADGE_QUERY){
    rep.status = EIPC_PERM;
    (void)ipc_reply(req->rcvid, &rep);
    return;
  }

  if(req->tag == SRV_OP_FINDPID){
    char name[PM_PROC_NAME_MAX];
    if(read_srv_cstr_grant(req, name, sizeof(name)) < 0 || name[0] == '\0'){
      rep.status = -1;
    } else if(strcmp(name, "init") == 0){
      rep.status = 1;
    } else {
      rep.status = -1;
      for(int i = 0; i < SVC_COUNT; i++){
        if(svc_eps[i] >= 0 && svc_state[i] == SVC_READY &&
           svc_pids[i] > 0 && strcmp(svcs[i].name, name) == 0){
          rep.status = svc_pids[i];
          break;
        }
      }
    }
    (void)ipc_reply(req->rcvid, &rep);
    return;
  }

  if(req->tag == SRV_OP_LIST){
    int max_n = (int)req->data[0];
    if(max_n < 0){
      rep.status = -1;
      (void)ipc_reply(req->rcvid, &rep);
      return;
    }
    if(max_n > 0){
      uint64 need = (uint64)(uint32)max_n * sizeof(struct pm_proc_info);
      if((req->grant_flags[0] & IPC_GRANT_W) == 0 ||
         need > (uint64)req->grant_len[0]){
        rep.status = -1;
        (void)ipc_reply(req->rcvid, &rep);
        return;
      }
    }

    int total = 0;
    struct pm_proc_info root_info;
    memset(&root_info, 0, sizeof(root_info));
    root_info.pid = 1;
    root_info.ppid = 0;
    root_info.tier = PROC_TIER_FREE;
    root_info.state = PM_STATE_LIVE;
    root_info.flags = PM_INFO_SVC;
    srv_strcopy(root_info.name, "init", PM_PROC_NAME_MAX);
    srv_list_scratch[total++] = root_info;

    for(int i = 0; i < SVC_COUNT; i++){
      if(svc_eps[i] < 0 || svc_state[i] != SVC_READY || svc_pids[i] <= 0)
        continue;
      struct pm_proc_info info;
      memset(&info, 0, sizeof(info));
      info.pid = svc_pids[i];
      info.ppid = 1;
      info.tier = svcs[i].tier;
      info.state = PM_STATE_LIVE;
      info.flags = PM_INFO_SVC;
      srv_strcopy(info.name, svcs[i].name, PM_PROC_NAME_MAX);

      int pos = total++;
      while(pos > 0 && srv_list_scratch[pos - 1].pid > info.pid){
        srv_list_scratch[pos] = srv_list_scratch[pos - 1];
        pos--;
      }
      srv_list_scratch[pos] = info;
    }

    rep.data[0] = (uint64)total;
    if(max_n == 0){
      rep.status = total;
      (void)ipc_reply(req->rcvid, &rep);
      return;
    }

    int copy_n = (total < max_n) ? total : max_n;
    if(copy_n > 0){
      int grc = ipc_grant_write(req->rcvid, 0, 0, srv_list_scratch,
                                (uint64)copy_n * sizeof(struct pm_proc_info));
      if(grc == EIPC_DEAD)
        return;
      if(grc != EIPC_OK){
        rep.status = -1;
        rep.data[0] = 0;
        (void)ipc_reply(req->rcvid, &rep);
        return;
      }
    }
    rep.status = copy_n;
    (void)ipc_reply(req->rcvid, &rep);
    return;
  }

  rep.status = EIPC_INVAL;
  (void)ipc_reply(req->rcvid, &rep);
}

static int
call_service_ping(int cli_cap, uint64 ping_op)
{
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = ping_op;
  if(ipc_call(cli_cap, &req, &resp) != EIPC_OK || resp.status != 0)
    return -1;
  return 0;
}

static int
ping_service_sync(int master_ep, uint64 ping_op)
{
  int cli_cap = ipc_cap_mint(master_ep, CAP_W, 0);
  if(cli_cap < 0)
    return -1;
  int rc = call_service_ping(cli_cap, ping_op);
  ipc_close(cli_cap);
  return rc;
}

static void
reopen_init_stdio(void)
{
  init_stdio_ok = 0;
  close(0);
  close(1);
  close(2);
  int fd0 = open("console", O_RDWR);
  if(fd0 < 0){
    mknod("console", CONSOLE, 0);
    fd0 = open("console", O_RDWR);
    if(fd0 < 0)
      return;
  }
  if(fd0 != 0){
    close(fd0);
    return;
  }
  int fd1 = dup(0);
  int fd2 = dup(0);
  if(fd1 == 1 && fd2 == 2)
    init_stdio_ok = 1;
}

static int
service_deps_open(enum svc_id id)
{
  if(svc_eps[id] < 0 || svc_state[id] == SVC_CLOSED)
    return 0;
  uint32 mask = svcs[id].open_deps;
  for(int i = 0; i < SVC_COUNT; i++){
    if((mask & SVC_BIT(i)) && (svc_eps[i] < 0 || svc_state[i] == SVC_CLOSED))
      return 0;
  }
  return 1;
}

static int
service_deps_ready(enum svc_id id)
{
  uint32 mask = svcs[id].ready_deps;
  for(int i = 0; i < SVC_COUNT; i++){
    if((mask & SVC_BIT(i)) && svc_eps[i] >= 0 && svc_state[i] != SVC_READY)
      return 0;
  }
  return 1;
}

static int
has_pending_services(void)
{
  for(int i = 0; i < SVC_COUNT; i++){
    if(svc_eps[i] >= 0 && svc_state[i] != SVC_READY)
      return 1;
  }
  return 0;
}

// ---- Service spawning & async recovery state machine ----

// Cold-create, ELF-load, authorize, register, and resume one service process.
// Returns child PID (> 0) on success, or -1 on pre-resume failure (rolling back
// any CREATED task via proc_abort so zero zombie or capability state leaks).
static int
spawn_service_process(enum svc_id id)
{
  const struct svc_manifest *m = &svcs[id];
  if(!service_deps_open(id) || !init_archive_has(m->name))
    return -1;

  // Advance vfsd->FS badge epoch so FS daemons reject stale prior-instance handles.
  uint64 vfs_epoch = 0;
  for(int i = 0; i < m->ncaps; i++){
    if(m->caps[i].flags & CAP_TMPL_VFS_EPOCH){
      vfs_epoch = ++vfs_client_epoch;
      if(vfs_epoch == 0)
        return -1;
      break;
    }
  }

  char dev_buf[SVC_INT_BUFSZ];
  char *sargv[3];
  sargv[0] = (char *)m->name;
  if(m->flags & SVC_FLAG_PASS_DEV_ARG){
    fmt_int(m->dev_id, dev_buf);
    sargv[1] = dev_buf;
    sargv[2] = 0;
  } else {
    sargv[1] = 0;
  }

  int pid = proc_create();
  if(pid < 0)
    return -1;

  int is_pm = (m->flags & SVC_FLAG_GRANT_PM) != 0;
  int irq = (m->dev_id > 0 && m->dev_id < NDEV_ID) ? dev_irqs[m->dev_id] : 0;
  if(m->dev_id > 0 && irq <= 0){
    (void)proc_abort(pid);
    return -1;
  }

  struct proc_priv priv;
  int need_priv = 0;
  memset(&priv, 0, sizeof(priv));
  if(is_pm){
    priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_TASK | SYSCALL_MASK_PM;
    need_priv = 1;
  } else if(m->flags & SVC_FLAG_GRANT_TIMER){
    priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_TIMER;
    need_priv = 1;
  } else if(m->dev_id > 0){
    priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_IRQ | SYSCALL_MASK_DEV |
                        (m->dev_id == DEV_ID_BLK0 ? SYSCALL_MASK_PMEM : 0);
    priv.irq_mask = (1ULL << irq);
    priv.dev_mask = (1U << m->dev_id);
    need_priv = 1;
  }

  struct proc_exec_commit commit;
  if(init_load_service(pid, m->name, sargv, &commit) < 0 ||
     proc_set_tier(pid, m->tier) < 0 ||
     (need_priv && proc_set_priv(pid, &priv) < 0)){
    (void)proc_abort(pid);
    return -1;
  }

  for(int i = 0; i < m->ncaps; i++){
    const struct svc_cap_tmpl *c = &m->caps[i];
    int ep = (c->flags & CAP_TMPL_INIT_EP) ? init_master_ep : svc_eps[c->ep_id];
    if(ep < 0){
      if(c->flags & CAP_TMPL_OPT)
        continue;
      (void)proc_abort(pid);
      return -1;
    }
    uint64 badge = (c->flags & CAP_TMPL_VFS_EPOCH) ? vfs_epoch : c->badge;
    if(ipc_cap_grant(0, pid, ep, c->rights, badge, c->name) < 0){
      (void)proc_abort(pid);
      return -1;
    }
  }

  if(proc_resume(pid, &commit) < 0){
    (void)proc_abort(pid);
    return -1;
  }

  return pid;
}

static int
handle_probe_done(enum svc_id id, const struct ipc_async_done *done)
{
  if((uint)id >= SVC_COUNT || svc_state[id] != SVC_PROBING ||
     svc_probe_cookie[id] == 0 || svc_probe_cookie[id] != done->cookie)
    return 0;

  svc_probe_cookie[id] = 0;
  const struct svc_manifest *m = &svcs[id];
  int pid = svc_pids[id];

  // Failed/dead probe: kill wedged instance so proc_reap() drives retry.
  if(done->ipc_ret != EIPC_OK || done->reply.status != 0){
    if(pid > 0)
      (void)proc_kill(pid);
    svc_has_due[id] = 0;
    return 1;
  }

  svc_state[id] = SVC_READY;
  svc_has_due[id] = 0;

  if(id == SVC_TIMER)
    timer_has_target = 0;

  if(m->restart_notify != 0)
    notify_service(m->notify_svc, m->restart_notify);
  // Coalesce and fan out restart notifies to vfsd for ready SVC_BLK-backed FS daemons.
  if(id == SVC_BLK){
    uint64 fanout[SVC_COUNT];
    memset(fanout, 0, sizeof(fanout));
    for(int j = 0; j < SVC_COUNT; j++){
      if((svcs[j].ready_deps & SVC_BIT(SVC_BLK)) &&
         svc_state[j] == SVC_READY &&
         svcs[j].restart_notify != 0 &&
         (uint)svcs[j].notify_svc < SVC_COUNT)
        fanout[svcs[j].notify_svc] |= svcs[j].restart_notify;
    }
    for(int t = 0; t < SVC_COUNT; t++){
      if(fanout[t] != 0)
        notify_service((enum svc_id)t, fanout[t]);
    }
  }

  // Reopen init stdio once vfsd or the console pipeline comes back.
  if((id == SVC_VFS ||
      (!init_stdio_ok && (m->flags & SVC_FLAG_STDIO_DEP))) &&
     console_alive()){
    reopen_init_stdio();
  }

  if(console_alive())
    printf("init: restarted %s (pid %d)\n", m->name, pid);

  return 1;
}

static int
handle_one_async_done(const struct ipc_async_done *d)
{
  uint64 cookie = d->cookie;
  if((cookie & 1ULL) == 0){
    if(timer_inflight_cnt > 0)
      timer_inflight_cnt--;
    if(timer_inflight_cnt == 0 || cookie == timer_latest_cookie)
      timer_has_target = 0;
    return 1;
  }
  enum svc_id id = (enum svc_id)((cookie >> 1) & 0x7fULL);
  return handle_probe_done(id, d);
}

static int
drain_async_events(void)
{
  int progressed = 0;
  struct ipc_async_done done[8];
  int n;
  while((n = ipc_areap(init_recv_cap, done, 8)) > 0){
    for(int k = 0; k < n; k++){
      if(handle_one_async_done(&done[k]))
        progressed = 1;
    }
    if(done[n - 1].more == 0)
      break;
  }
  return progressed;
}

// Enforce probe timeout, circuit-break dead deps/crash-loops, gate on ready_deps
// + backoff, then respawn and submit async ping (killing child if probe fails).
static int
step_one_service(enum svc_id id)
{
  const struct svc_manifest *m = &svcs[id];
  if(svc_eps[id] < 0 || svc_state[id] == SVC_CLOSED ||
     svc_state[id] == SVC_READY || (m->flags & SVC_FLAG_GRANT_PM))
    return 0;

  uint now = (uint)uptime();

  if(svc_state[id] == SVC_PROBING){
    if(svc_has_due[id] && tick_reached(now, svc_due_tick[id])){
      svc_probe_cookie[id] = 0;
      svc_has_due[id] = 0;
      if(svc_pids[id] > 0)
        (void)proc_kill(svc_pids[id]);
      return 1;
    }
    return 0;
  }

  if(!service_deps_open(id)){
    close_svc_endpoint(id);
    if(console_alive())
      printf("init: failed to restart %s, endpoint closed\n", m->name);
    return 1;
  }

  if(svc_crash_streak[id] > SVC_MAX_RAPID_RESTARTS){
    close_svc_endpoint(id);
    if(console_alive())
      printf("init: %s crash loop detected, endpoint closed\n", m->name);
    return 1;
  }

  if(!service_deps_ready(id))
    return 0;

  if(svc_has_due[id] && !tick_reached(now, svc_due_tick[id]))
    return 0;

  svc_has_due[id] = 0;
  int pid = spawn_service_process(id);
  if(pid < 0){
    // Transient pre-resume failure (e.g. zero free pages): retry in 1 tick
    // without incrementing svc_crash_streak so temporary OOM never trips
    // the permanent crash-loop circuit breaker.
    svc_has_due[id] = 1;
    svc_due_tick[id] = (uint)uptime() + 1U;
    return 0;
  }

  int probe_cap = ipc_cap_mint(svc_eps[id], CAP_W, 0);
  if(probe_cap < 0){
    (void)proc_kill(pid);
    svc_pids[id] = pid;
    svc_state[id] = SVC_PROBING;
    svc_probe_cookie[id] = 0;
    svc_has_due[id] = 0;
    return 1;
  }

  uint64 cookie = alloc_probe_cookie(id);
  struct ipc_request_msg preq;
  memset(&preq, 0, sizeof(preq));
  preq.tag = m->ping_op;
  int arc = ipc_acall(probe_cap, init_recv_cap, cookie, &preq, 0, 0);
  ipc_close(probe_cap);
  if(arc != EIPC_OK){
    (void)proc_kill(pid);
    svc_pids[id] = pid;
    svc_state[id] = SVC_PROBING;
    svc_probe_cookie[id] = 0;
    svc_has_due[id] = 0;
    return 1;
  }

  svc_pids[id] = pid;
  svc_state[id] = SVC_PROBING;
  svc_probe_cookie[id] = cookie;
  svc_has_due[id] = 1;
  svc_due_tick[id] = (uint)uptime() + SVC_PROBE_TIMEOUT_TICKS;
  return 1;
}

static int
step_services(void)
{
  int progressed = 0;
  for(int i = 0; i < SVC_COUNT; i++){
    if(step_one_service((enum svc_id)i))
      progressed = 1;
  }
  return progressed;
}

// FORK_CLEAN_CAPS gives sh only public client caps, never master endpoints.
static int
try_spawn_shell(void)
{
  if(sh_pid > 0 || has_pending_services() || !console_alive())
    return 0;

  uint now = (uint)uptime();
  if(sh_has_due && !tick_reached(now, sh_due_tick))
    return 0;

  sh_has_due = 0;
  if(!init_stdio_ok)
    reopen_init_stdio();
  if(console_alive())
    printf("init: starting sh\n");
  sh_last_spawn = (uint)uptime();
  sh_ever_spawned = 1;

  struct pm_cap_spec sh_caps[4] = {
    { svc_eps[SVC_VFS],   CAP_W, 0,               CAP_NAME_VFSD },
    { svc_eps[SVC_PROC],  CAP_W, 0,               CAP_NAME_PROCD },
    { svc_eps[SVC_TIMER], CAP_W, 0,               CAP_NAME_TIMERD },
    { init_master_ep,     CAP_W, SRV_BADGE_QUERY, CAP_NAME_SRVD },
  };
  int pid = proc_fork_cfg(FORK_CLEAN_CAPS, PROC_TIER_FREE, sh_caps, 4);
  if(pid < 0){
    sh_has_due = 1;
    sh_due_tick = (uint)uptime() + 2U;
    return 0;
  }
  if(pid == 0){
    char *sh_envp[] = { "PATH=.:/", 0 };
    execve("/sh", sh_argv, sh_envp);
    if(console_alive())
      printf("init: exec sh failed\n");
    exit(1);
  }
  sh_pid = pid;
  return 1;
}

static int
find_earliest_due(uint *due_out)
{
  int found = 0;
  uint best = 0;

  for(int i = 0; i < SVC_COUNT; i++){
    if(svc_eps[i] >= 0 &&
       (svc_state[i] == SVC_DOWN || svc_state[i] == SVC_PROBING) &&
       svc_has_due[i]){
      if(svc_state[i] == SVC_DOWN && !service_deps_ready((enum svc_id)i))
        continue;
      if(!found || tick_before(svc_due_tick[i], best)){
        best = svc_due_tick[i];
        found = 1;
      }
    }
  }

  if(sh_pid <= 0 && !has_pending_services() && console_alive() && sh_has_due){
    if(!found || tick_before(sh_due_tick, best)){
      best = sh_due_tick;
      found = 1;
    }
  }

  if(found && due_out)
    *due_out = best;
  return found;
}

// Schedule or shorten a non-blocking TIMER_OP_SLEEP onto init_recv_cap for
// the earliest active backoff / probe-timeout / shell-cooldown deadline.
// Returns 1 if a deadline already arrived while computing `now` so the caller
// should immediately re-pump before blocking in ipc_recv().
static int
arm_supervisor_timer(void)
{
  uint earliest = 0;
  if(!find_earliest_due(&earliest))
    return 0;

  uint now = (uint)uptime();
  if(tick_reached(now, earliest))
    return 1;

  if(svc_state[SVC_TIMER] != SVC_READY || timerd_cli_cap < 0)
    return 0;

  // Bound sleep to INIT_TIMER_MAX_STEP; allow <= 2 overlapping sleeps when shortening.
  uint rem = earliest - now;
  uint delta = (rem > INIT_TIMER_MAX_STEP) ? INIT_TIMER_MAX_STEP : rem;
  uint want_tick = now + delta;

  if(timer_has_target){
    if(!tick_before(want_tick, timer_target_tick) || timer_inflight_cnt >= 2)
      return 0;
  }

  uint64 cookie = alloc_timer_cookie();
  struct ipc_request_msg treq;
  memset(&treq, 0, sizeof(treq));
  treq.tag = TIMER_OP_SLEEP;
  treq.data[0] = (uint64)delta;
  if(ipc_acall(timerd_cli_cap, init_recv_cap, cookie, &treq, 0, 0) == EIPC_OK){
    timer_inflight_cnt++;
    timer_has_target = 1;
    timer_target_tick = want_tick;
    timer_latest_cookie = cookie;
  }
  return 0;
}

static int
bootstrap_core_services(void)
{
  if(init_archive_init() < 0)
    return -1;

  init_master_ep = ipc_ep_create();
  if(init_master_ep < 0)
    return -1;
  init_recv_cap = ipc_cap_mint(init_master_ep, CAP_R, 0);
  if(init_recv_cap < 0)
    return -1;
  if(pm_bind(init_recv_cap, PM_NOTIFY_EXIT) != EIPC_OK)
    return -1;

  for(int i = 0; i < SVC_COUNT; i++){
    int dev_id = svcs[i].dev_id;
    if(dev_id > 0 && dev_irqs[dev_id] <= 0){
      struct dev_info info;
      if(devinfo(dev_id, &info) < 0 || info.irq <= 0)
        return -1;
      dev_irqs[dev_id] = info.irq;
    }
    svc_eps[i] = ipc_ep_create();
    svc_pids[i] = -1;
    svc_state[i] = SVC_DOWN;
    svc_last_restart[i] = 0;
    svc_crash_streak[i] = 0;
    svc_has_due[i] = 0;
    svc_due_tick[i] = 0;
    svc_probe_cookie[i] = 0;
    if(svc_eps[i] < 0)
      return -1;
  }

  for(int i = 0; i < SVC_COUNT; i++){
    const struct svc_manifest *m = &svcs[i];
    int pid = spawn_service_process((enum svc_id)i);
    if(pid < 0)
      return -1;

    if(m->flags & SVC_FLAG_GRANT_PM){
      procd_cli_cap = ipc_cap_mint(svc_eps[i], CAP_W, 0);
      if(procd_cli_cap < 0 ||
         ipc_cap_set_name(procd_cli_cap, CAP_NAME_PROCD) != EIPC_OK ||
         call_service_ping(procd_cli_cap, m->ping_op) < 0)
        return -1;
    } else {
      if(ping_service_sync(svc_eps[i], m->ping_op) < 0)
        return -1;
    }

    svc_pids[i] = pid;
    svc_state[i] = SVC_READY;
  }

  vfs_cli_cap = ipc_cap_mint(svc_eps[SVC_VFS], CAP_W, 0);
  if(vfs_cli_cap < 0 ||
     ipc_cap_set_name(vfs_cli_cap, CAP_NAME_VFSD) != EIPC_OK ||
     call_service_ping(vfs_cli_cap, VFS_OP_PING) < 0)
    return -1;

  timerd_cli_cap = ipc_cap_mint(svc_eps[SVC_TIMER], CAP_W, 0);
  if(timerd_cli_cap < 0 ||
     ipc_cap_set_name(timerd_cli_cap, CAP_NAME_TIMERD) != EIPC_OK ||
     call_service_ping(timerd_cli_cap, TIMER_OP_PING) < 0)
    return -1;

  return 0;
}

int
main(void)
{
  if(bootstrap_core_services() < 0)
    exit(1);

  reopen_init_stdio();

  for(;;){
    for(;;){
      int progressed = 0;
      if(reap_service_exits() > 0)
        progressed = 1;
      if(reap_user_zombies() > 0)
        progressed = 1;
      if(step_services() > 0)
        progressed = 1;
      if(try_spawn_shell() > 0)
        progressed = 1;
      if(!progressed)
        break;
    }

    // Fall back to brief tick poll while timerd itself is restarting.
    if(svc_state[SVC_TIMER] == SVC_DOWN && svc_eps[SVC_TIMER] >= 0){
      uint t0 = (uint)uptime();
      while((uint)uptime() == t0){
        if(reap_service_exits() > 0)
          break;
      }
      continue;
    }

    if(arm_supervisor_timer() > 0)
      continue;

    struct ipc_msg ev;
    memset(&ev, 0, sizeof(ev));
    if(ipc_recv(init_recv_cap, &ev) != EIPC_OK)
      continue;
    if(ev.type == IPC_MSG_ASYNC){
      (void)handle_one_async_done(&ev.async);
      if(ev.async.more > 0)
        (void)drain_async_events();
      continue;
    }
    if(ev.type == IPC_MSG_NOTIFY){
      if(ev.notify & INIT_NOTIFY_CHILD_EXIT)
        user_exit_pending = 1;
      continue;
    }
    if(ev.type == IPC_MSG_REQUEST && ev.req.rcvid != 0)
      handle_srv_query(&ev.req);
  }
}
