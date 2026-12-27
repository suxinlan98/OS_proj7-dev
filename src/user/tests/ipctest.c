#include "kernel/include/types.h"
#include "kernel/include/param.h"
#include "kernel/include/memlayout.h"
#include "kernel/include/ipc.h"
#include "kernel/include/irq.h"
#include "kernel/include/devdrv.h"
#include "kernel/include/syscall.h"
#include "abi/pm_abi.h"
#include "abi/srv_abi.h"
#include "abi/timer_abi.h"
#include "abi/vfs_abi.h"
#include "user/lib/user.h"

static void
assert_eq_impl(long actual, long expected, const char *msg, int line)
{
  if(actual != expected){
    printf("FAIL [ipctest.c:%d] %s: got %ld, expected %ld\n",
           line, msg, actual, expected);
    exit(1);
  }
}

#define ASSERT_EQ(actual, expected, msg) \
  assert_eq_impl((long)(actual), (long)(expected), (msg), __LINE__)

struct cap_grant_spec {
  int    src_cap;
  uint32 rights;
  uint64 badge;
};

// Spawn a child process via procd's atomic FROZEN assembly (proc_fork_cfg),
// optionally locking its topology tier and delegating specs[0..nspecs-1]
// prior to scheduling (zero 1-shot bootstrap endpoint; no CAP_R or CAP_GRANT_*
// ever crosses fork). Returns child PID (> 0) in parent, 0 in child.
static int
fork_with_caps_tiered(const struct cap_grant_spec *specs, int nspecs,
                      int *out_slots, int tier)
{
  ASSERT_EQ(nspecs >= 0 && nspecs <= 8, 1, "nspecs within bounds");

  struct pm_cap_spec pm_specs[8];
  memset(pm_specs, 0, sizeof(pm_specs));
  for(int i = 0; i < nspecs; i++){
    pm_specs[i].src_cap = specs[i].src_cap;
    pm_specs[i].rights = specs[i].rights;
    pm_specs[i].badge = specs[i].badge;
    pm_specs[i].name[0] = '_';
    pm_specs[i].name[1] = 'f';
    pm_specs[i].name[2] = 'g';
    pm_specs[i].name[3] = '.';
    pm_specs[i].name[4] = (char)('0' + i);
    pm_specs[i].name[5] = '\0';
  }

  int pid = proc_fork_cfg(0, tier, pm_specs, nspecs);
  ASSERT_EQ(pid >= 0, 1, "fork_with_caps proc_fork_cfg");
  if(pid == 0){
    int vcap = vfs_cap();
    int pcap = procd_cap();
    int tcap = timerd_cap();
    int scap = srvd_cap();
    // Clear temp "_fg.<idx>" names from proc_fork_cfg and drop non-requested test caps.
    for(int i = 0; i < nspecs; i++){
      char cname[8] = { '_', 'f', 'g', '.', (char)('0' + i), '\0' };
      int s = ipc_cap_find(cname);
      ASSERT_EQ(s >= 0, 1, "child find granted cap");
      ASSERT_EQ(ipc_cap_set_name(s, 0), EIPC_OK, "child clear temp cap name");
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

static int
fork_with_caps(const struct cap_grant_spec *specs, int nspecs, int *out_slots)
{
  return fork_with_caps_tiered(specs, nspecs, out_slots, PROC_TIER_FREE);
}

// 1. Test factory ep_create, single-CAP_R uniqueness, badge monotonicity & fork CLOFORK
static void
test_cap_permissions_and_badge(void)
{
  printf("[1/15] testing single-CAP_R, badge monotonicity & fork CLOFORK... ");

  // ipc_ep_create() returns pure control-plane CAP_GRANT_R | CAP_GRANT_W.
  int master = ipc_ep_create();
  ASSERT_EQ(master >= 0, 1, "ipc_ep_create factory");

  struct ipc_msg msg;
  struct ipc_request_msg m;
  struct ipc_reply_msg r;
  memset(&msg, 0, sizeof(msg));
  memset(&m, 0, sizeof(m));
  memset(&r, 0, sizeof(r));
  ASSERT_EQ(ipc_recv(master, &msg), EIPC_PERM, "factory cannot recv");
  ASSERT_EQ(ipc_send(master, &m), EIPC_PERM, "factory cannot send");
  ASSERT_EQ(ipc_call(master, &m, &r), EIPC_PERM, "factory cannot call");
  ASSERT_EQ(ipc_notify(master, 1), EIPC_PERM, "factory cannot notify");

  // CAP_R / CAP_GRANT_R reject non-zero badges; at most ONE CAP_R may exist.
  ASSERT_EQ(ipc_cap_mint(master, CAP_R, 1), EIPC_INVAL, "CAP_R non-zero badge rejected");
  ASSERT_EQ(ipc_cap_mint(master, CAP_GRANT_R, 1), EIPC_INVAL, "CAP_GRANT_R non-zero badge rejected");

  int rcap = ipc_cap_mint(master, CAP_R, 0);
  ASSERT_EQ(rcap >= 0, 1, "mint sole CAP_R");
  ASSERT_EQ(ipc_cap_mint(master, CAP_R, 0), EIPC_BUSY, "second CAP_R rejected with EIPC_BUSY");

  // Scoped CAP_GRANT_W badge monotonicity: non-zero badge cannot be forged or cleared.
  int scoped_gw = ipc_cap_mint(master, CAP_GRANT_W, 0xCAFE1234ULL);
  ASSERT_EQ(scoped_gw >= 0, 1, "mint scoped CAP_GRANT_W");
  ASSERT_EQ(ipc_cap_mint(scoped_gw, CAP_W, 0x9999ULL), EIPC_PERM, "badge forgery blocked");
  ASSERT_EQ(ipc_cap_mint(scoped_gw, CAP_W, 0), EIPC_PERM, "badge clearing blocked");
  int send_only = ipc_cap_mint(scoped_gw, CAP_W, 0xCAFE1234ULL);
  ASSERT_EQ(send_only >= 0, 1, "mint preserving scoped badge");
  ASSERT_EQ(ipc_close(scoped_gw), EIPC_OK, "close scoped_gw");

  // NULL message pointer rejected on ipc_send & ipc_recv.
  ASSERT_EQ(ipc_send(send_only, 0), EIPC_INVAL, "NULL ipc_send rejected");
  ASSERT_EQ(ipc_recv(rcap, 0), EIPC_INVAL, "NULL ipc_recv rejected");
  ASSERT_EQ(ipc_recv(send_only, &msg), EIPC_PERM, "recv on CAP_W-only cap");
  ASSERT_EQ(ipc_cap_mint(send_only, CAP_W, 0xCAFE1234ULL), EIPC_PERM, "mint without CAP_GRANT_W");

  // Combined CAP_W | CAP_GRANT_W must ALSO be non-inheritable across fork().
  int sup_w = ipc_cap_mint(master, CAP_W | CAP_GRANT_W, 0);
  ASSERT_EQ(sup_w >= 0, 1, "mint CAP_W|CAP_GRANT_W");

  int pid = fork();
  if(pid == 0){
    // CAP_R and CAP_GRANT_* slots were NOT inherited across fork()!
    ASSERT_EQ(ipc_close(master), EIPC_INVAL, "factory not inherited across fork");
    ASSERT_EQ(ipc_close(rcap), EIPC_INVAL, "CAP_R not inherited across fork");
    ASSERT_EQ(ipc_close(sup_w), EIPC_INVAL, "CAP_W|CAP_GRANT_W not inherited across fork");

    // Full 64-bit req.tag freedom: high-bit tags (1ULL<<63), ((1ULL<<63)|1),
    // and ~0ULL are unreserved user opcodes delivered as IPC_MSG_REQUEST.
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = (1ULL << 63);
    req.data[0] = 111;
    ASSERT_EQ(ipc_send(send_only, &req), EIPC_OK, "send high-bit tag (1ULL<<63)");

    req.tag = (1ULL << 63) | 1ULL;
    req.data[0] = 222;
    ASSERT_EQ(ipc_send(send_only, &req), EIPC_OK, "send high-bit tag ((1ULL<<63)|1)");

    req.tag = ~0ULL;
    req.badge = 0xDEADBEEFULL;
    req.sender_pid = 0x7777;
    req.data[0] = 999;
    ASSERT_EQ(ipc_send(send_only, &req), EIPC_OK, "child ipc_send ~0ULL on inherited CAP_W");
    ASSERT_EQ(ipc_close(send_only), EIPC_OK, "child close send_only");
    exit(0);
  }

  ASSERT_EQ(ipc_close(send_only), EIPC_OK, "parent close send_only");
  ASSERT_EQ(ipc_close(sup_w), EIPC_OK, "parent close sup_w");

  ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_OK, "parent ipc_recv tag 1<<63");
  ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "msg 1 type is IPC_MSG_REQUEST");
  ASSERT_EQ(msg.reserved, 0, "msg 1 reserved zero");
  ASSERT_EQ(msg.req.tag, (long)(1ULL << 63), "received unreserved tag (1ULL<<63)");
  ASSERT_EQ(msg.req.data[0], 111, "msg 1 payload");

  ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_OK, "parent ipc_recv tag (1<<63)|1");
  ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "msg 2 type is IPC_MSG_REQUEST");
  ASSERT_EQ(msg.req.tag, (long)((1ULL << 63) | 1ULL), "received unreserved tag ((1ULL<<63)|1)");
  ASSERT_EQ(msg.req.data[0], 222, "msg 2 payload");

  ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_OK, "parent ipc_recv tag ~0ULL");
  ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "msg 3 type is IPC_MSG_REQUEST");
  ASSERT_EQ(msg.req.tag, (long)(~0ULL), "received tag ~0ULL");
  ASSERT_EQ(msg.req.badge, 0xCAFE1234ULL, "kernel overwrote forged badge");
  ASSERT_EQ(msg.req.sender_pid, pid, "kernel overwrote forged sender_pid");
  ASSERT_EQ(msg.req.data[0], 999, "received payload");

  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "child exit status");
  ASSERT_EQ(ipc_close(rcap), EIPC_OK, "close rcap");
  ASSERT_EQ(ipc_close(master), EIPC_OK, "close master");
  printf("OK\n");
}

// 2. Test synchronous rendezvous (both slow/fast paths) & sender EOF
static void
test_sync_send_recv_eof(void)
{
  printf("[2/15] testing sync send/recv & no-sender EOF... ");

  int master = ipc_ep_create();
  int recv_only = ipc_cap_mint(master, CAP_R, 0);
  int send_only = ipc_cap_mint(master, CAP_W, 0x77);
  ASSERT_EQ(ipc_close(master), EIPC_OK, "close master");

  int pid = fork();
  if(pid == 0){
    // recv_only (CAP_R) is automatically stripped in child; only send_only remains.
    ASSERT_EQ(ipc_close(recv_only), EIPC_INVAL, "CAP_R absent in child");
    struct ipc_request_msg msg;
    memset(&msg, 0, sizeof(msg));

    // Delay first send so parent blocks (slow path); second queues while paused.
    pause(2);
    msg.tag = 1;
    msg.data[0] = 0xAAAA;
    ASSERT_EQ(ipc_send(send_only, &msg), EIPC_OK, "send 1");

    msg.tag = 2;
    msg.data[0] = 0xBBBB;
    ASSERT_EQ(ipc_send(send_only, &msg), EIPC_OK, "send 2");

    ipc_close(send_only);
    exit(0);
  }

  ipc_close(send_only);
  struct ipc_msg rmsg;
  ASSERT_EQ(ipc_recv(recv_only, &rmsg), EIPC_OK, "recv 1");
  ASSERT_EQ(rmsg.type, IPC_MSG_REQUEST, "msg 1 type");
  ASSERT_EQ(rmsg.req.tag, 1, "msg 1 tag");
  ASSERT_EQ(rmsg.req.data[0], 0xAAAA, "msg 1 data");

  pause(2);
  ASSERT_EQ(ipc_recv(recv_only, &rmsg), EIPC_OK, "recv 2");
  ASSERT_EQ(rmsg.type, IPC_MSG_REQUEST, "msg 2 type");
  ASSERT_EQ(rmsg.req.tag, 2, "msg 2 tag");
  ASSERT_EQ(rmsg.req.data[0], 0xBBBB, "msg 2 data");

  ASSERT_EQ(ipc_recv(recv_only, &rmsg), EIPC_DEAD, "recv EOF after last sender closes");
  ipc_close(recv_only);

  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "child status");
  printf("OK\n");
}

// 3. Test multi-client concurrent RPC against a single ipc_reply_recv server
static void
test_concurrent_rpc(void)
{
  printf("[3/15] testing 4-client concurrent RPC (ipc_call + ipc_reply_recv)... ");

  const int NCLIENTS = 4;
  const int NITER = 150;
  const uint64 OP_ADD_MUL = 10;
  const uint64 OP_STOP = 99;

  int srv_ep = ipc_ep_create();
  int admin_cap = ipc_cap_mint(srv_ep, CAP_W, 1);
  struct cap_grant_spec spec = { srv_ep, CAP_R, 0 };
  int srv_recv = -1;
  int srv_pid = fork_with_caps(&spec, 1, &srv_recv);
  if(srv_pid == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    uint64 prev_rcvid = 0;
    for(;;){
      int rc = ipc_reply_recv(srv_recv, prev_rcvid, prev_rcvid ? &rep : 0, &msg);
      ASSERT_EQ(rc, EIPC_OK, "server reply_recv");
      ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "server reply_recv type");
      if(msg.req.tag == OP_STOP){
        memset(&rep, 0, sizeof(rep));
        rep.status = EIPC_OK;
        rep.data[0] = 0x55AA;
        ASSERT_EQ(ipc_reply(msg.req.rcvid, &rep), EIPC_OK, "final shutdown reply");
        break;
      }
      ASSERT_EQ(msg.req.tag, OP_ADD_MUL, "server expected OP_ADD_MUL");
      memset(&rep, 0, sizeof(rep));
      rep.status = EIPC_OK;
      rep.data[0] = (msg.req.data[0] + msg.req.data[1]) * msg.req.badge;
      rep.data[1] = msg.req.badge;
      prev_rcvid = msg.req.rcvid;
    }
    ipc_close(srv_recv);
    exit(0);
  }

  for(int c = 0; c < NCLIENTS; c++){
    uint64 badge = 100 + c;
    int cli_cap = ipc_cap_mint(srv_ep, CAP_W, badge);
    int pid = fork();
    if(pid == 0){
      for(int i = 0; i < NITER; i++){
        struct ipc_request_msg req;
        struct ipc_reply_msg resp;
        memset(&req, 0, sizeof(req));
        req.tag = OP_ADD_MUL;
        req.data[0] = i;
        req.data[1] = c * 10;
        ASSERT_EQ(ipc_call(cli_cap, &req, &resp), EIPC_OK, "client ipc_call");
        ASSERT_EQ(resp.status, EIPC_OK, "rpc reply status");
        uint64 expected = (uint64)(i + c * 10) * badge;
        ASSERT_EQ(resp.data[0], expected, "rpc computed value");
        ASSERT_EQ(resp.data[1], badge, "rpc echoed client badge");
      }
      ipc_close(cli_cap);
      exit(0);
    }
    ipc_close(cli_cap);
  }

  for(int c = 0; c < NCLIENTS; c++){
    int st = 0;
    wait(&st);
    ASSERT_EQ(st, 0, "client exit status");
  }

  ipc_close(srv_ep);
  struct ipc_request_msg stop_req;
  struct ipc_reply_msg stop_resp;
  memset(&stop_req, 0, sizeof(stop_req));
  stop_req.tag = OP_STOP;
  ASSERT_EQ(ipc_call(admin_cap, &stop_req, &stop_resp), EIPC_OK, "admin stop call");
  ASSERT_EQ(stop_resp.status, EIPC_OK, "stop reply status");
  ASSERT_EQ(stop_resp.data[0], 0x55AA, "stop reply magic");
  ipc_close(admin_cap);

  int srv_st = 0;
  wait(&srv_st);
  ASSERT_EQ(srv_st, 0, "server exit status");
  printf("OK\n");
}

// 4. Test 3-tier chained microkernel RPC: App -> FS Server -> Disk Driver
static void
test_chained_three_tier_rpc(void)
{
  printf("[4/15] testing 3-tier chained RPC (App -> FS -> Disk)... ");

  int fs_ep = ipc_ep_create();
  int disk_ep = ipc_ep_create();
  int fs_client_cap = ipc_cap_mint(fs_ep, CAP_W, 0x2001);
  // Pin disk_ep until middle FS hop spawns to avoid premature EIPC_DEAD.
  int disk_pin = ipc_cap_mint(disk_ep, CAP_W, 0);

  struct cap_grant_spec disk_spec = { disk_ep, CAP_R, 0 };
  int disk_recv = -1;
  if(fork_with_caps(&disk_spec, 1, &disk_recv) == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    ASSERT_EQ(ipc_recv(disk_recv, &msg), EIPC_OK, "disk recv");
    ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "disk recv type");
    ASSERT_EQ(msg.req.badge, 0x3001, "disk verified FS badge");
    ASSERT_EQ(msg.req.tag, 0xD15C, "disk read opcode");

    memset(&rep, 0, sizeof(rep));
    rep.status = EIPC_OK;
    rep.data[0] = msg.req.data[0] * 4096 + 0xABCD;
    ASSERT_EQ(ipc_reply(0, &rep), EIPC_INVAL, "zero rcvid rejected");
    ASSERT_EQ(ipc_reply(msg.req.rcvid, 0), EIPC_INVAL, "null reply rejected");
    ASSERT_EQ(ipc_reply(msg.req.rcvid, &rep), EIPC_OK, "disk reply");
    ASSERT_EQ(ipc_reply(msg.req.rcvid, &rep), EIPC_DEAD, "duplicate reply with spent rcvid");
    ipc_close(disk_recv);
    exit(0);
  }

  struct cap_grant_spec fs_specs[2] = {
    { fs_ep,   CAP_R, 0 },
    { disk_ep, CAP_W, 0x3001 },
  };
  int fs_slots[2];
  if(fork_with_caps(fs_specs, 2, fs_slots) == 0){
    int fs_recv = fs_slots[0];
    int disk_cli = fs_slots[1];
    struct ipc_msg app_msg;
    struct ipc_request_msg disk_req;
    struct ipc_reply_msg disk_resp, app_rep;
    ASSERT_EQ(ipc_recv(fs_recv, &app_msg), EIPC_OK, "fs recv from app");
    ASSERT_EQ(app_msg.type, IPC_MSG_REQUEST, "fs recv type");
    ASSERT_EQ(app_msg.req.badge, 0x2001, "fs verified App badge");

    memset(&disk_req, 0, sizeof(disk_req));
    disk_req.tag = 0xD15C;
    disk_req.data[0] = app_msg.req.data[0] + 10;
    ASSERT_EQ(ipc_call(disk_cli, &disk_req, &disk_resp), EIPC_OK, "fs -> disk call");
    ASSERT_EQ(disk_resp.status, EIPC_OK, "disk reply status");

    memset(&app_rep, 0, sizeof(app_rep));
    app_rep.status = EIPC_OK;
    app_rep.data[0] = disk_resp.data[0] + 1;
    ASSERT_EQ(ipc_reply(app_msg.req.rcvid, &app_rep), EIPC_OK, "fs -> app reply");

    ipc_close(disk_cli);
    ipc_close(fs_recv);
    exit(0);
  }

  ipc_close(disk_pin);
  ipc_close(fs_ep);
  ipc_close(disk_ep);

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  req.tag = 1;
  req.data[0] = 5;
  ASSERT_EQ(ipc_call(fs_client_cap, &req, &resp), EIPC_OK, "app -> fs call");
  ASSERT_EQ(resp.status, EIPC_OK, "app reply status");
  ASSERT_EQ(resp.data[0], 15 * 4096 + 0xABCD + 1, "end-to-end 3-tier result");
  ipc_close(fs_client_cap);

  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "tier child 1");
  wait(&st);
  ASSERT_EQ(st, 0, "tier child 2");
  printf("OK\n");
}

// 5. Test kill() unlink safety & server crash recovery
static void
test_kill_and_crash_recovery(void)
{
  printf("[5/15] testing kill() queue unlink & server crash recovery... ");

  int ep = ipc_ep_create();
  int rcap = ipc_cap_mint(ep, CAP_R, 0);
  int send_cap = ipc_cap_mint(ep, CAP_W, 0x88);
  ipc_close(ep);

  int victim = fork();
  if(victim == 0){
    struct ipc_request_msg m;
    memset(&m, 0, sizeof(m));
    m.tag = 0xBAD;
    ipc_send(send_cap, &m);
    exit(0);
  }

  pause(2);
  ASSERT_EQ(kill(victim), 0, "kill blocked sender");
  int st = 0;
  wait(&st);

  int healthy = fork();
  if(healthy == 0){
    struct ipc_request_msg m;
    memset(&m, 0, sizeof(m));
    m.tag = 0x600D;
    ASSERT_EQ(ipc_send(send_cap, &m), EIPC_OK, "healthy send after kill");
    ipc_close(send_cap);
    exit(0);
  }
  ipc_close(send_cap);

  struct ipc_msg rmsg;
  ASSERT_EQ(ipc_recv(rcap, &rmsg), EIPC_OK, "recv after victim killed");
  ASSERT_EQ(rmsg.type, IPC_MSG_REQUEST, "healthy message type");
  ASSERT_EQ(rmsg.req.tag, 0x600D, "received healthy message");
  wait(&st);
  ASSERT_EQ(st, 0, "healthy sender exit");
  ipc_close(rcap);

  // Part B: Server crashes mid-RPC while client is in BLOCKED_REPLY
  int crash_ep = ipc_ep_create();
  int crash_cli = ipc_cap_mint(crash_ep, CAP_W, 0x99);
  struct cap_grant_spec cspec = { crash_ep, CAP_R, 0 };
  int crash_srv = -1;
  if(fork_with_caps(&cspec, 1, &crash_srv) == 0){
    struct ipc_msg msg;
    ASSERT_EQ(ipc_recv(crash_srv, &msg), EIPC_OK, "crashing server recv");
    exit(1);
  }
  ipc_close(crash_ep);

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  req.tag = 123;
  ASSERT_EQ(ipc_call(crash_cli, &req, &resp), EIPC_DEAD, "client detects dead server");
  ipc_close(crash_cli);
  wait(&st);
  printf("OK\n");
}

// 6. Test asynchronous notifications (coalescing & wakeup)
static void
test_async_notifications(void)
{
  printf("[6/15] testing async notifications (coalescing & wakeup)... ");

  int ep = ipc_ep_create();
  int rcap = ipc_cap_mint(ep, CAP_R, 0);
  int notify_cap = ipc_cap_mint(ep, CAP_N, 0);
  int write_only = ipc_cap_mint(ep, CAP_W, 0);
  ipc_close(ep);

  struct ipc_request_msg dummy_req;
  struct ipc_reply_msg dummy_resp;
  memset(&dummy_req, 0, sizeof(dummy_req));
  memset(&dummy_resp, 0, sizeof(dummy_resp));
  dummy_req.tag = 1;
  struct ipc_msg msg;
  memset(&msg, 0, sizeof(msg));
  ASSERT_EQ(ipc_send(notify_cap, &dummy_req), EIPC_PERM, "CAP_N cannot ipc_send");
  ASSERT_EQ(ipc_call(notify_cap, &dummy_req, &dummy_resp), EIPC_PERM, "CAP_N cannot ipc_call");
  ASSERT_EQ(ipc_recv(notify_cap, &msg), EIPC_PERM, "CAP_N cannot ipc_recv");
  ASSERT_EQ(ipc_notify(write_only, 1ULL), EIPC_PERM, "CAP_W cannot ipc_notify");
  ASSERT_EQ(ipc_close(write_only), EIPC_OK, "close write_only");

  ASSERT_EQ(ipc_notify(notify_cap, (1ULL << 0)), EIPC_OK, "notify bit 0");
  ASSERT_EQ(ipc_notify(notify_cap, (1ULL << 3)), EIPC_OK, "notify bit 3");
  ASSERT_EQ(ipc_notify(notify_cap, (1ULL << 7)), EIPC_OK, "notify bit 7");
  ASSERT_EQ(ipc_notify(notify_cap, (1ULL << 63)), EIPC_OK, "notify bit 63");

  ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_OK, "recv coalesced notify");
  ASSERT_EQ(msg.type, IPC_MSG_NOTIFY, "type is IPC_MSG_NOTIFY");
  ASSERT_EQ(msg.reserved, 0, "reserved is zero on notify");
  ASSERT_EQ(msg.notify,
            (long)((1ULL << 0) | (1ULL << 3) | (1ULL << 7) | (1ULL << 63)),
            "merged 64-bit bitmask including bit 63");

  int pid = fork();
  if(pid == 0){
    pause(2);
    ASSERT_EQ(ipc_notify(notify_cap, 0xF00DULL), EIPC_OK, "child notify wakeup");
    ipc_close(notify_cap);
    exit(0);
  }
  ipc_close(notify_cap);

  ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_OK, "woken by child notify");
  ASSERT_EQ(msg.type, IPC_MSG_NOTIFY, "wakeup notify type");
  ASSERT_EQ(msg.reserved, 0, "wakeup notify reserved is zero");
  ASSERT_EQ(msg.notify, 0xF00DULL, "wakeup notify bits");
  ipc_close(rcap);

  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "notify child exit");
  printf("OK\n");
}

// 7. Test multi-caller rcvid (out-of-order, ABA & 18-caller fan-in)
static void
test_deferred_multi_reply_and_aba(void)
{
  printf("[7/15] testing multi-caller rcvid (out-of-order, ABA & 18-caller fan-in)... ");

  int ep = ipc_ep_create();
  int rcap = ipc_cap_mint(ep, CAP_R, 0);
  for(int i = 0; i < 3; i++){
    int ccap = ipc_cap_mint(ep, CAP_W, 0x500 + i);
    if(fork() == 0){
      struct ipc_request_msg req;
      struct ipc_reply_msg resp;
      memset(&req, 0, sizeof(req));
      req.tag = 10 + i;
      req.data[0] = 100 + i;
      ASSERT_EQ(ipc_call(ccap, &req, &resp), EIPC_OK, "deferred client call");
      ASSERT_EQ(resp.status, EIPC_OK, "deferred reply status");
      ASSERT_EQ(resp.data[0], (uint64)(100 + i) * 10, "out-of-order reply matched right client");
      ipc_close(ccap);
      exit(0);
    }
    ipc_close(ccap);
  }

  struct ipc_msg reqs[3];
  struct ipc_reply_msg rep;
  for(int i = 0; i < 3; i++){
    ASSERT_EQ(ipc_recv(rcap, &reqs[i]), EIPC_OK, "recv without replying previous");
    ASSERT_EQ(reqs[i].type, IPC_MSG_REQUEST, "deferred recv type");
  }
  for(int i = 2; i >= 0; i--){
    memset(&rep, 0, sizeof(rep));
    rep.status = EIPC_OK;
    rep.data[0] = reqs[i].req.data[0] * 10;
    ASSERT_EQ(ipc_reply(reqs[i].req.rcvid, &rep), EIPC_OK, "reverse-order ipc_reply");
  }
  for(int i = 0; i < 3; i++){
    int st = 0;
    wait(&st);
    ASSERT_EQ(st, 0, "deferred client exit");
  }

  // Part B: ABA generation check when a BLOCKED_REPLY client is killed and slot is reused
  int ccap = ipc_cap_mint(ep, CAP_W, 0x700);
  int victim = fork();
  if(victim == 0){
    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    memset(&req, 0, sizeof(req));
    req.tag = 1;
    ipc_call(ccap, &req, &resp);
    exit(0);
  }

  struct ipc_msg vreq;
  ASSERT_EQ(ipc_recv(rcap, &vreq), EIPC_OK, "recv victim call");
  ASSERT_EQ(vreq.type, IPC_MSG_REQUEST, "victim call type");
  uint64 stale_rcvid = vreq.req.rcvid;

  ASSERT_EQ(kill(victim), 0, "kill BLOCKED_REPLY victim");
  wait(0);

  int newcomer = fork();
  if(newcomer == 0){
    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    memset(&req, 0, sizeof(req));
    req.tag = 2;
    req.data[0] = 0xCAFE;
    ASSERT_EQ(ipc_call(ccap, &req, &resp), EIPC_OK, "newcomer ipc_call");
    ASSERT_EQ(resp.status, EIPC_OK, "newcomer reply status");
    ASSERT_EQ(resp.data[0], 0xCAFE + 1, "newcomer got its own reply");
    ipc_close(ccap);
    exit(0);
  }
  ipc_close(ccap);

  struct ipc_msg nreq;
  ASSERT_EQ(ipc_recv(rcap, &nreq), EIPC_OK, "recv newcomer call");
  ASSERT_EQ(nreq.type, IPC_MSG_REQUEST, "newcomer call type");
  memset(&rep, 0, sizeof(rep));
  rep.status = -99;
  rep.data[0] = 0xBADBAD;
  ASSERT_EQ(ipc_reply(stale_rcvid, &rep), EIPC_DEAD, "stale rcvid rejected by gen check");

  rep.status = EIPC_OK;
  rep.data[0] = nreq.req.data[0] + 1;
  ASSERT_EQ(ipc_reply(nreq.req.rcvid, &rep), EIPC_OK, "valid newcomer rcvid reply");
  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "newcomer exit");
  ipc_close(rcap);
  ipc_close(ep);

  // Part C: 18 concurrent deferred callers queued in sendq + Priority-1 async notify
  const int NCONC = 18;
  int fan_ep = ipc_ep_create();
  int gate_ep = ipc_ep_create();
  int gate_n = ipc_cap_mint(gate_ep, CAP_N, 0);
  int fan_n = ipc_cap_mint(fan_ep, CAP_N, 0);

  struct cap_grant_spec fan_specs[2] = {
    { fan_ep,  CAP_R, 0 },
    { gate_ep, CAP_R, 0 },
  };
  int fan_slots[2];
  if(fork_with_caps(fan_specs, 2, fan_slots) == 0){
    int srv_r = fan_slots[0];
    int gate_r = fan_slots[1];
    uint64 rcvids[18];
    uint64 vals[18];
    struct ipc_msg m;
    struct ipc_reply_msg r;

    // Wait until parent has queued all 18 callers and posted notify 0x42.
    ASSERT_EQ(ipc_recv(gate_r, &m), EIPC_OK, "fan-in server gate start");
    ASSERT_EQ(m.type, IPC_MSG_NOTIFY, "fan-in gate notify type");
    ipc_close(gate_r);

    ASSERT_EQ(ipc_recv(srv_r, &m), EIPC_OK, "recv notify ahead of sendq");
    ASSERT_EQ(m.type, IPC_MSG_NOTIFY, "received notify first");
    ASSERT_EQ(m.notify, 0x42, "notify bitmask preserved");

    for(int i = 0; i < NCONC; i++){
      ASSERT_EQ(ipc_recv(srv_r, &m), EIPC_OK, "accept concurrent caller");
      ASSERT_EQ(m.type, IPC_MSG_REQUEST, "fan-in caller type");
      rcvids[i] = m.req.rcvid;
      vals[i] = m.req.data[0];
    }
    for(int i = 0; i < NCONC; i++){
      memset(&r, 0, sizeof(r));
      r.status = EIPC_OK;
      r.data[0] = vals[i] + 1000;
      ASSERT_EQ(ipc_reply(rcvids[i], &r), EIPC_OK, "reply concurrent caller");
    }
    ipc_close(srv_r);
    exit(0);
  }
  ipc_close(gate_ep);

  for(int i = 0; i < NCONC; i++){
    int wcap = ipc_cap_mint(fan_ep, CAP_W, 0x800 + i);
    if(fork() == 0){
      ipc_close(gate_n);
      ipc_close(fan_n);
      struct ipc_request_msg req;
      struct ipc_reply_msg resp;
      memset(&req, 0, sizeof(req));
      req.tag = 77;
      req.data[0] = i;
      ASSERT_EQ(ipc_call(wcap, &req, &resp), EIPC_OK, "concurrent client call");
      ASSERT_EQ(resp.status, EIPC_OK, "concurrent reply status");
      ASSERT_EQ(resp.data[0], (uint64)i + 1000, "concurrent client result");
      ipc_close(wcap);
      exit(0);
    }
    ipc_close(wcap);
  }
  ipc_close(fan_ep);

  pause(3);
  ASSERT_EQ(ipc_notify(fan_n, 0x42), EIPC_OK, "post notify while sendq populated");
  ipc_close(fan_n);
  ASSERT_EQ(ipc_notify(gate_n, 1ULL), EIPC_OK, "release fan-in server");
  ipc_close(gate_n);

  for(int i = 0; i < NCONC + 1; i++){
    wait(&st);
    ASSERT_EQ(st, 0, "concurrent fan-in child exit");
  }
  printf("OK\n");
}

// 8. Test default-deny hardware IRQ authorization & RPC benchmark
static void
test_irq_routing_and_bench(void)
{
  printf("[8/15] testing default-deny hardware IRQ authorization & RPC benchmark... ");

  int ep_raw = ipc_ep_create();
  int ep = ipc_cap_mint(ep_raw, CAP_R, 0);
  int ep_w = ipc_cap_mint(ep_raw, CAP_W, 0);
  ipc_close(ep_raw);

  // Unprivileged processes cannot delegate any IRQ/syscall privileges via proc_set_priv.
  struct proc_priv priv;
  memset(&priv, 0, sizeof(priv));
  priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_IRQ;
  priv.irq_mask = (1ULL << UART0_IRQ);
  ASSERT_EQ(proc_set_priv(getpid(), &priv), -1, "unprivileged proc_set_priv(UART0_IRQ) denied");
  priv.irq_mask = (1ULL << VIRTIO0_IRQ);
  ASSERT_EQ(proc_set_priv(getpid(), &priv), -1, "unprivileged proc_set_priv(VIRTIO0_IRQ) denied");
  priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_ROOT;
  priv.irq_mask = 0;
  ASSERT_EQ(proc_set_priv(getpid(), &priv), -1, "unprivileged proc_set_priv(ROOT) denied");
  ASSERT_EQ(proc_set_priv(1, &priv), -1, "unprivileged proc_set_priv(init) denied");

  // All SYSCALL_MASK_IRQ syscalls are rejected at the syscall_mask front door
  // with -1 for unprivileged processes (leaking zero active-route state).
  int bad_irqs[3] = { -1, 0, NIRQ };
  for(int i = 0; i < 3; i++){
    int irq = bad_irqs[i];
    ASSERT_EQ(irq_bind(irq, ep, 1ULL), -1, "irq_bind invalid irq rejected");
    ASSERT_EQ(irq_enable(irq, ep), -1, "irq_enable invalid irq rejected");
    ASSERT_EQ(irq_ack(irq, ep), -1, "irq_ack invalid irq rejected");
    ASSERT_EQ(irq_disable(irq, ep), -1, "irq_disable invalid irq rejected");
    ASSERT_EQ(irq_unbind(irq, ep), -1, "irq_unbind invalid irq rejected");
  }
  ASSERT_EQ(irq_bind(15, -1, 1ULL), -1, "irq_bind bad cap rejected");
  ASSERT_EQ(irq_bind(15, ep_w, 1ULL), -1, "irq_bind non-CAP_R cap rejected");
  ASSERT_EQ(irq_bind(15, ep, 0ULL), -1, "irq_bind zero bit rejected");

  // Active service-owned hardware IRQs (UART0_IRQ, VIRTIO0_IRQ) cannot be hijacked or manipulated.
  int svc_irqs[2] = { UART0_IRQ, VIRTIO0_IRQ };
  for(int i = 0; i < 2; i++){
    int irq = svc_irqs[i];
    ASSERT_EQ(irq_bind(irq, ep, 1ULL), -1, "active driver IRQ bind rejected");
    ASSERT_EQ(irq_enable(irq, ep), -1, "active driver IRQ enable denied");
    ASSERT_EQ(irq_ack(irq, ep), -1, "active driver IRQ ack denied");
    ASSERT_EQ(irq_disable(irq, ep), -1, "active driver IRQ disable denied");
    ASSERT_EQ(irq_unbind(irq, ep), -1, "active driver IRQ unbind denied");
  }

  // Unbound hardware IRQs remain strictly default-deny for unprivileged processes.
  int ungranted_irqs[2] = { 15, NIRQ - 1 };
  for(int i = 0; i < 2; i++){
    int irq = ungranted_irqs[i];
    ASSERT_EQ(irq_bind(irq, ep, (1ULL << i)), -1, "ungranted hw IRQ bind denied");
    ASSERT_EQ(irq_enable(irq, ep), -1, "unbound hw IRQ enable rejected");
    ASSERT_EQ(irq_ack(irq, ep), -1, "unbound hw IRQ ack rejected");
    ASSERT_EQ(irq_disable(irq, ep), -1, "unbound hw IRQ disable rejected");
    ASSERT_EQ(irq_unbind(irq, ep), -1, "unbound hw IRQ unbind rejected");
  }

  ASSERT_EQ(ipc_close(ep_w), EIPC_OK, "close ep_w");
  ASSERT_EQ(ipc_close(ep), EIPC_OK, "close ep");

  // All SYSCALL_MASK_DEV syscalls (devinfo, dev_map, dev_unmap, dev_ctl) are
  // strictly denied to unprivileged processes with zero metadata leakage.
  memset(&priv, 0, sizeof(priv));
  priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_DEV;
  priv.dev_mask = (1U << DEV_ID_UART0) | (1U << DEV_ID_BLK0);
  ASSERT_EQ(proc_set_priv(getpid(), &priv), -1, "unprivileged proc_set_priv(SYSCALL_MASK_DEV) denied");

  struct dev_info dinfo;
  memset(&dinfo, 0, sizeof(dinfo));
  ASSERT_EQ(devinfo(DEV_ID_UART0, &dinfo), -1, "unprivileged devinfo(UART0) denied");
  ASSERT_EQ(devinfo(DEV_ID_BLK0, &dinfo), -1, "unprivileged devinfo(BLK0) denied");
  ASSERT_EQ(devinfo(-1, &dinfo), -1, "unprivileged devinfo(-1) denied");
  ASSERT_EQ(devinfo(NDEV_ID, &dinfo), -1, "unprivileged devinfo(NDEV_ID) denied");
  ASSERT_EQ(devinfo(DEV_ID_BLK0, 0), -1, "unprivileged devinfo(NULL) denied");
  ASSERT_EQ(dinfo.irq, 0, "rejected devinfo leaked irq");
  ASSERT_EQ(dinfo.bus_type, 0, "rejected devinfo leaked bus_type");
  ASSERT_EQ(dinfo.region_mask, 0, "rejected devinfo leaked region_mask");
  ASSERT_EQ(dinfo.flags, 0, "rejected devinfo leaked flags");

  uint64 dsz = 0;
  ASSERT_EQ(dev_map(DEV_ID_UART0, DEV_REGION_MMIO0, &dsz) == MAP_FAILED, 1,
            "unprivileged dev_map(UART0, MMIO0) denied");
  ASSERT_EQ(dev_map(DEV_ID_BLK0, DEV_REGION_MMIO0, &dsz) == MAP_FAILED, 1,
            "unprivileged dev_map(BLK0, MMIO0) denied");
  ASSERT_EQ(dev_map(DEV_ID_BLK0, DEV_REGION_PCI_CFG, &dsz) == MAP_FAILED, 1,
            "unprivileged dev_map(BLK0, PCI_CFG) denied");
  ASSERT_EQ(dev_map(DEV_ID_BLK0, DEV_REGION_BAR0, 0) == MAP_FAILED, 1,
            "unprivileged dev_map(BLK0, BAR0) denied");
  ASSERT_EQ(dev_map(-1, 0, 0) == MAP_FAILED, 1,
            "unprivileged dev_map(invalid dev) denied");
  ASSERT_EQ(dev_map(DEV_ID_BLK0, DEV_MAX_REGIONS, 0) == MAP_FAILED, 1,
            "unprivileged dev_map(invalid region) denied");
  ASSERT_EQ(dsz, 0, "rejected dev_map untouched size_out");

  ASSERT_EQ(dev_unmap(0x3fc0000000UL), -1, "unprivileged dev_unmap(high_va) denied");
  ASSERT_EQ(dev_unmap(0), -1, "unprivileged dev_unmap(0) denied");

  ASSERT_EQ(dev_ctl(DEV_ID_BLK0, DEV_CTL_SET_BUS_MASTER, 0), -1,
            "unprivileged dev_ctl(BLK0, 0) denied");
  ASSERT_EQ(dev_ctl(DEV_ID_BLK0, DEV_CTL_SET_BUS_MASTER, 1), -1,
            "unprivileged dev_ctl(BLK0, 1) denied");
  ASSERT_EQ(dev_ctl(DEV_ID_UART0, DEV_CTL_SET_BUS_MASTER, 0), -1,
            "unprivileged dev_ctl(UART0, 0) denied");

  // Isolated CAP_R with zero send_refs and zero ksources_refs returns EIPC_DEAD immediately.
  int ep2_raw = ipc_ep_create();
  int ep2 = ipc_cap_mint(ep2_raw, CAP_R, 0);
  ipc_close(ep2_raw);
  struct ipc_msg msg;
  ASSERT_EQ(ipc_recv(ep2, &msg), EIPC_DEAD, "isolated CAP_R EOF with zero senders/ksources");
  ipc_close(ep2);
  printf("OK\n");

  const int BENCH_N = 2000;
  int bench_ep = ipc_ep_create();
  int cli_cap = ipc_cap_mint(bench_ep, CAP_W, 1);
  struct cap_grant_spec bspec = { bench_ep, CAP_R, 0 };
  int bench_srv = -1;
  if(fork_with_caps(&bspec, 1, &bench_srv) == 0){
    struct ipc_msg bmsg;
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));
    uint64 prev_rcvid = 0;
    for(int i = 0; i < BENCH_N; i++){
      ipc_reply_recv(bench_srv, prev_rcvid, prev_rcvid ? &rep : 0, &bmsg);
      rep.status = EIPC_OK;
      rep.data[0] = bmsg.req.data[0] + 1;
      prev_rcvid = bmsg.req.rcvid;
    }
    ipc_reply(prev_rcvid, &rep);
    ipc_close(bench_srv);
    exit(0);
  }
  ipc_close(bench_ep);

  int t0 = uptime();
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  for(int i = 0; i < BENCH_N; i++){
    req.data[0] = i;
    ipc_call(cli_cap, &req, &resp);
  }
  int ipc_ticks = uptime() - t0;
  ipc_close(cli_cap);
  wait(0);

  int p2c[2], c2p[2];
  pipe(p2c);
  pipe(c2p);
  int ppid = fork();
  if(ppid == 0){
    close(p2c[1]);
    close(c2p[0]);
    struct ipc_request_msg rbuf;
    struct ipc_reply_msg wbuf;
    memset(&wbuf, 0, sizeof(wbuf));
    for(int i = 0; i < BENCH_N; i++){
      int got = 0;
      while(got < (int)sizeof(rbuf)){
        int n = read(p2c[0], (char *)&rbuf + got, sizeof(rbuf) - got);
        if(n <= 0)
          exit(1);
        got += n;
      }
      ASSERT_EQ(write(c2p[1], &wbuf, sizeof(wbuf)), (int)sizeof(wbuf), "pipe child write");
    }
    close(p2c[0]);
    close(c2p[1]);
    exit(0);
  }
  close(p2c[0]);
  close(c2p[1]);
  int t1 = uptime();
  struct ipc_request_msg wbuf;
  struct ipc_reply_msg rbuf;
  memset(&wbuf, 0, sizeof(wbuf));
  for(int i = 0; i < BENCH_N; i++){
    ASSERT_EQ(write(p2c[1], &wbuf, sizeof(wbuf)), (int)sizeof(wbuf), "pipe parent write");
    int got = 0;
    while(got < (int)sizeof(rbuf)){
      int n = read(c2p[0], (char *)&rbuf + got, sizeof(rbuf) - got);
      if(n <= 0)
        break;
      got += n;
    }
    ASSERT_EQ(got, (int)sizeof(rbuf), "pipe parent read");
  }
  int pipe_ticks = uptime() - t1;
  close(p2c[1]);
  close(c2p[0]);
  wait(0);

  printf("benchmark (%d round-trips, %dB req / %dB resp): ipc_call=%d ticks, pipe=%d ticks\n",
         BENCH_N, (int)sizeof(struct ipc_request_msg), (int)sizeof(struct ipc_reply_msg),
         ipc_ticks, pipe_ticks);
}

// 9. Test ipc_call_grant multi-slot grants, unaligned cross-page streaming, & nested FS staging
static void
test_call_grant_multi_slot_and_fs_pipeline(void)
{
  printf("[9/15] testing ipc_call_grant multi-slot grants & nested FS read pipeline... ");

  const uint LEN = 8192 + 373;
  int ep = ipc_ep_create();
  int cli_cap = ipc_cap_mint(ep, CAP_W, 0xABCD);
  struct cap_grant_spec gspec = { ep, CAP_R, 0 };
  int srv_cap = -1;
  if(fork_with_caps(&gspec, 1, &srv_cap) == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    ASSERT_EQ(ipc_recv(srv_cap, &msg), EIPC_OK, "multi-grant srv recv");
    ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "multi-grant srv type");
    ASSERT_EQ(msg.req.badge, 0xABCD, "multi-grant badge");
    ASSERT_EQ(msg.req.grant_len[0], LEN, "slot 0 len");
    ASSERT_EQ(msg.req.grant_flags[0], IPC_GRANT_R, "slot 0 flags");
    ASSERT_EQ(msg.req.grant_len[1], 0, "slot 1 sparse len");
    ASSERT_EQ(msg.req.grant_flags[1], IPC_GRANT_NONE, "slot 1 sparse flags");
    ASSERT_EQ(msg.req.grant_len[2], LEN, "slot 2 len");
    ASSERT_EQ(msg.req.grant_flags[2], IPC_GRANT_W, "slot 2 flags");
    ASSERT_EQ(msg.req.grant_len[3], 64, "slot 3 len");
    ASSERT_EQ(msg.req.grant_flags[3], IPC_GRANT_R | IPC_GRANT_W, "slot 3 RW flags");

    uchar *chunk = (uchar *)sbrk(4096);
    uint64 checksum = 0;
    for(uint off = 0; off < LEN; ){
      uint n = LEN - off;
      if(n > 1000)
        n = 1000;
      ASSERT_EQ(ipc_grant_read(msg.req.rcvid, 0, chunk, off, n), EIPC_OK, "chunk read slot 0");
      for(uint i = 0; i < n; i++){
        checksum += chunk[i];
        chunk[i] ^= 0x5A;
      }
      ASSERT_EQ(ipc_grant_write(msg.req.rcvid, 2, off, chunk, n), EIPC_OK, "chunk write slot 2");
      off += n;
    }

    uchar rw[64];
    ASSERT_EQ(ipc_grant_read(msg.req.rcvid, 3, rw, 0, 64), EIPC_OK, "read slot 3");
    for(int i = 0; i < 64; i++)
      rw[i] = (uchar)(rw[i] + 3);
    ASSERT_EQ(ipc_grant_write(msg.req.rcvid, 3, 0, rw, 64), EIPC_OK, "write slot 3");

    memset(&rep, 0, sizeof(rep));
    rep.status = (int)LEN;
    rep.data[0] = checksum;
    ASSERT_EQ(ipc_reply(msg.req.rcvid, &rep), EIPC_OK, "multi-grant reply");
    ipc_close(srv_cap);
    exit(0);
  }
  ipc_close(ep);

  char *raw_in = sbrk(LEN + 128);
  char *raw_out = sbrk(LEN + 128);
  uchar *in_buf = (uchar *)(raw_in + 37);
  uchar *out_buf = (uchar *)(raw_out + 91);
  uchar rw_buf[64];

  uint64 expected_sum = 0;
  for(uint i = 0; i < LEN; i++){
    in_buf[i] = (uchar)((i * 31 + 17) & 0xFF);
    expected_sum += in_buf[i];
    out_buf[i] = 0;
  }
  for(int i = 0; i < 64; i++)
    rw_buf[i] = (uchar)i;

  struct ipc_grant grants[4] = {
    [0] = { .va = (uint64)in_buf,  .len = LEN, .flags = IPC_GRANT_R },
    [1] = { .va = 0,               .len = 0,   .flags = IPC_GRANT_NONE },
    [2] = { .va = (uint64)out_buf, .len = LEN, .flags = IPC_GRANT_W },
    [3] = { .va = (uint64)rw_buf,  .len = 64,  .flags = IPC_GRANT_R | IPC_GRANT_W },
  };
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  req.tag = 0x100;

  ASSERT_EQ(ipc_call_grant(cli_cap, &req, &resp, grants, 4), EIPC_OK, "client ipc_call_grant");
  ASSERT_EQ(resp.status, (int)LEN, "reply byte count");
  ASSERT_EQ(resp.data[0], expected_sum, "inline uint64 scalar checksum");

  for(uint i = 0; i < LEN; i++)
    ASSERT_EQ(out_buf[i], (uchar)(in_buf[i] ^ 0x5A), "transformed byte mismatch");
  for(int i = 0; i < 64; i++)
    ASSERT_EQ(rw_buf[i], (uchar)(i + 3), "rw slot mismatch");

  sbrk(-(int)(2 * (LEN + 128)));
  ipc_close(cli_cap);
  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "multi-grant srv exit");

  // Nested 2-hop FS read simulation (App -> vfsd [4KB stage + f->off] -> ext2d) with short EOF
  int vfs_ep = ipc_ep_create();
  int ext2_ep = ipc_ep_create();
  int vfs_cli = ipc_cap_mint(vfs_ep, CAP_W, 1);
  int ext2_pin = ipc_cap_mint(ext2_ep, CAP_W, 0);

  struct cap_grant_spec ext2_spec = { ext2_ep, CAP_R, 0 };
  int ext2_srv = -1;
  if(fork_with_caps(&ext2_spec, 1, &ext2_srv) == 0){
    const uint FILE_SZ = 5000;
    uchar *disk_blk = (uchar *)sbrk(4096);
    for(;;){
      struct ipc_msg emsg;
      struct ipc_reply_msg erep;
      if(ipc_recv(ext2_srv, &emsg) != EIPC_OK || emsg.type != IPC_MSG_REQUEST)
        break;
      if(emsg.req.tag == 99){
        memset(&erep, 0, sizeof(erep));
        ipc_reply(emsg.req.rcvid, &erep);
        break;
      }
      uint off = (uint)emsg.req.data[0];
      uint req_n = emsg.req.grant_len[0];
      uint avail = (off < FILE_SZ) ? (FILE_SZ - off) : 0;
      uint n = (req_n < avail) ? req_n : avail;
      for(uint i = 0; i < n; i++)
        disk_blk[i] = (uchar)(((off + i) * 7 + 3) & 0xFF);
      if(n > 0)
        ASSERT_EQ(ipc_grant_write(emsg.req.rcvid, 0, 0, disk_blk, n), EIPC_OK, "ext2d write vfsd");
      memset(&erep, 0, sizeof(erep));
      erep.status = (int)n;
      ASSERT_EQ(ipc_reply(emsg.req.rcvid, &erep), EIPC_OK, "ext2d reply vfsd");
    }
    ipc_close(ext2_srv);
    exit(0);
  }

  struct cap_grant_spec vfs_specs[2] = {
    { vfs_ep,  CAP_R, 0 },
    { ext2_ep, CAP_W, 2 },
  };
  int vfs_slots[2];
  if(fork_with_caps(vfs_specs, 2, vfs_slots) == 0){
    int vfs_srv = vfs_slots[0];
    int ext2_cli = vfs_slots[1];
    uint64 f_off = 0;
    uchar *stage = (uchar *)sbrk(4096);
    struct ipc_msg vmsg;
    struct ipc_request_msg ereq;
    struct ipc_reply_msg vrep, eresp;

    ASSERT_EQ(ipc_recv(vfs_srv, &vmsg), EIPC_OK, "vfsd recv read");
    ASSERT_EQ(vmsg.type, IPC_MSG_REQUEST, "vfsd recv type");
    uint want = vmsg.req.grant_len[0];
    uint done = 0;
    while(done < want){
      uint chunk_n = want - done;
      if(chunk_n > 4096)
        chunk_n = 4096;
      struct ipc_grant sgrant = { .va = (uint64)stage, .len = chunk_n, .flags = IPC_GRANT_W };
      memset(&ereq, 0, sizeof(ereq));
      ereq.tag = 1;
      ereq.data[0] = f_off;
      ASSERT_EQ(ipc_call_grant(ext2_cli, &ereq, &eresp, &sgrant, 1), EIPC_OK, "vfsd->ext2d call_grant");
      if(eresp.status <= 0)
        break;
      uint got = (uint)eresp.status;
      ASSERT_EQ(ipc_grant_write(vmsg.req.rcvid, 0, done, stage, got), EIPC_OK, "vfsd->app grant_write");
      f_off += got;
      done += got;
      if(got < chunk_n)
        break;
    }
    memset(&vrep, 0, sizeof(vrep));
    vrep.status = (int)done;
    vrep.data[0] = f_off;
    ASSERT_EQ(ipc_reply(vmsg.req.rcvid, &vrep), EIPC_OK, "vfsd reply app");

    memset(&ereq, 0, sizeof(ereq));
    ereq.tag = 99;
    ipc_call(ext2_cli, &ereq, &eresp);
    ipc_close(ext2_cli);
    ipc_close(vfs_srv);
    exit(0);
  }

  ipc_close(ext2_pin);
  ipc_close(vfs_ep);
  ipc_close(ext2_ep);
  uchar *app_buf = (uchar *)sbrk(8192);
  memset(app_buf, 0xEE, 8192);
  struct ipc_grant agrant = { .va = (uint64)app_buf, .len = 8192, .flags = IPC_GRANT_W };
  memset(&req, 0, sizeof(req));
  req.tag = 1;
  ASSERT_EQ(ipc_call_grant(vfs_cli, &req, &resp, &agrant, 1), EIPC_OK, "app->vfsd read");
  ASSERT_EQ(resp.status, 5000, "EOF short read byte count");
  ASSERT_EQ(resp.data[0], 5000, "vfsd f->off updated accurately after short read");
  for(uint i = 0; i < 5000; i++)
    ASSERT_EQ(app_buf[i], (uchar)((i * 7 + 3) & 0xFF), "nested FS byte content");
  ASSERT_EQ(app_buf[5000], 0xEE, "bytes past EOF untouched");

  sbrk(-8192);
  ipc_close(vfs_cli);
  wait(&st); ASSERT_EQ(st, 0, "tier child 1");
  wait(&st); ASSERT_EQ(st, 0, "tier child 2");
  printf("OK\n");
}

static char cow_shared_page[4096] __attribute__((aligned(4096)));

// 10. Test ipc_grant_copy safety: permissions, bounds, .text protection, lazy sbrk, COW, & kill race
static void
test_ipc_grant_safety_cow_lazy_and_kill(void)
{
  printf("[10/15] testing ipc_grant guards, lazy sbrk, COW split & kill race... ");

  int ep = ipc_ep_create();
  int cli_cap = ipc_cap_mint(ep, CAP_W, 1);
  struct cap_grant_spec sspec = { ep, CAP_R, 0 };
  int srv_cap = -1;
  if(fork_with_caps(&sspec, 1, &srv_cap) == 0){
    struct ipc_msg m;
    struct ipc_reply_msg r;
    uchar tmp[64];
    memset(tmp, 0x77, sizeof(tmp));

    ASSERT_EQ(ipc_recv(srv_cap, &m), EIPC_OK, "case1 recv");
    ASSERT_EQ(m.type, IPC_MSG_REQUEST, "case1 type");
    ASSERT_EQ(m.req.grant_len[0], 0, "forged grant_len wiped by kernel");
    ASSERT_EQ(m.req.grant_flags[0], 0, "forged grant_flags wiped by kernel");
    ASSERT_EQ(ipc_grant_write(m.req.rcvid, 0, 0, tmp, 8), EIPC_PERM, "ungranted slot rejected");
    memset(&r, 0, sizeof(r));
    ipc_reply(m.req.rcvid, &r);

    ASSERT_EQ(ipc_recv(srv_cap, &m), EIPC_OK, "case2 recv");
    ASSERT_EQ(m.type, IPC_MSG_REQUEST, "case2 type");
    ASSERT_EQ(ipc_grant_write(m.req.rcvid, 0, 0, tmp, 8), EIPC_PERM, "write to R-only slot rejected");
    ASSERT_EQ(ipc_grant_read(m.req.rcvid, 1, tmp, 0, 8), EIPC_PERM, "read from W-only slot rejected");
    ASSERT_EQ(ipc_grant_write(m.req.rcvid, 1, 29, tmp, 4), EIPC_INVAL, "past-end write rejected");
    ASSERT_EQ(ipc_grant_write(m.req.rcvid, 1, ~0ULL, tmp, 1), EIPC_INVAL, "u64 overflow offset rejected");
    ASSERT_EQ(ipc_grant_write(m.req.rcvid, 1, 32, tmp, 0), EIPC_OK, "zero-len at boundary allowed");
    ASSERT_EQ(ipc_grant_write(m.req.rcvid, 2, 0, tmp, 16), EIPC_INVAL, "write over read-only .text rejected");
    ipc_reply(m.req.rcvid, &r);

    ASSERT_EQ(ipc_recv(srv_cap, &m), EIPC_OK, "case3 recv");
    ASSERT_EQ(m.type, IPC_MSG_REQUEST, "case3 type");
    uchar *pat = (uchar *)sbrk(4096);
    memset(pat, 0xA5, 4096);
    ASSERT_EQ(ipc_grant_write(m.req.rcvid, 0, 0, pat, 4096), EIPC_OK, "write into lazy sbrk page");
    ASSERT_EQ(ipc_grant_write(m.req.rcvid, 1, 0, pat, 4096), EIPC_OK, "write into COW shared page");
    ipc_reply(m.req.rcvid, &r);

    ipc_close(srv_cap);
    exit(0);
  }
  ipc_close(ep);

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  req.tag = 1;
  req.grant_len[0] = 4096;
  req.grant_flags[0] = IPC_GRANT_W;
  ASSERT_EQ(ipc_call(cli_cap, &req, &resp), EIPC_OK, "case1 call");
  ASSERT_EQ(ipc_call_grant(cli_cap, &req, &resp, 0, 1), EIPC_INVAL, "null grants with ngrants=1 rejected");
  ASSERT_EQ(ipc_call_grant(cli_cap, &req, &resp, (struct ipc_grant *)&req, NIPC_GRANTS + 1),
            EIPC_INVAL, "ngrants > NIPC_GRANTS rejected");

  uchar rbuf[32], wbuf[32];
  uint64 text_va = (uint64)test_cap_permissions_and_badge;
  uint64 text_head = *(volatile uint64 *)text_va;
  struct ipc_grant c2_grants[3] = {
    [0] = { .va = (uint64)rbuf, .len = 32, .flags = IPC_GRANT_R },
    [1] = { .va = (uint64)wbuf, .len = 32, .flags = IPC_GRANT_W },
    [2] = { .va = text_va,      .len = 32, .flags = IPC_GRANT_W },
  };
  ASSERT_EQ(ipc_call_grant(cli_cap, &req, &resp, c2_grants, 3), EIPC_OK, "case2 call_grant");
  ASSERT_EQ(*(volatile uint64 *)text_va, text_head, ".text remained intact");

  memset(cow_shared_page, 0x3C, sizeof(cow_shared_page));
  int cpid = fork();
  if(cpid == 0){
    char *lazy = sbrklazy(4096);
    struct ipc_grant c3_grants[2] = {
      [0] = { .va = (uint64)lazy,            .len = 4096, .flags = IPC_GRANT_W },
      [1] = { .va = (uint64)cow_shared_page, .len = 4096, .flags = IPC_GRANT_W },
    };
    ASSERT_EQ(ipc_call_grant(cli_cap, &req, &resp, c3_grants, 2), EIPC_OK, "case3 child call_grant");
    for(int i = 0; i < 4096; i++){
      ASSERT_EQ((uchar)lazy[i], 0xA5, "lazy page filled by ipc_grant_write");
      ASSERT_EQ((uchar)cow_shared_page[i], 0xA5, "child COW page updated");
    }
    ipc_close(cli_cap);
    exit(0);
  }
  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "case3 child exit");
  for(int i = 0; i < 4096; i++)
    ASSERT_EQ((uchar)cow_shared_page[i], 0x3C, "parent COW page isolated from ipc_grant_write");

  ipc_close(cli_cap);
  wait(&st);
  ASSERT_EQ(st, 0, "safety srv exit");

  int race_ep = ipc_ep_create();
  int race_cli = ipc_cap_mint(race_ep, CAP_W, 9);
  struct cap_grant_spec rspec = { race_ep, CAP_R, 0 };
  int race_srv_cap = -1;
  if(fork_with_caps(&rspec, 1, &race_srv_cap) == 0){
    uchar *page = (uchar *)sbrk(4096);
    memset(page, 0x55, 4096);
    struct ipc_msg m;
    struct ipc_reply_msg r;
    memset(&r, 0, sizeof(r));
    while(ipc_recv(race_srv_cap, &m) == EIPC_OK){
      if(m.type != IPC_MSG_REQUEST)
        continue;
      if(m.req.tag == 99){
        ipc_reply(m.req.rcvid, &r);
        break;
      }
      int dead = 0;
      for(int pass = 0; pass < 16 && !dead; pass++){
        for(uint off = 0; off < m.req.grant_len[0]; off += 4096){
          int rc = ipc_grant_write(m.req.rcvid, 0, off, page, 4096);
          if(rc == EIPC_DEAD){
            dead = 1;
            break;
          }
          ASSERT_EQ(rc, EIPC_OK, "race ipc_grant_write");
        }
      }
      ipc_reply(m.req.rcvid, &r);
    }
    ipc_close(race_srv_cap);
    exit(0);
  }
  ipc_close(race_ep);

  for(int iter = 0; iter < 16; iter++){
    int v = fork();
    if(v == 0){
      char *big = sbrklazy(65536);
      struct ipc_grant g = { .va = (uint64)big, .len = 65536, .flags = IPC_GRANT_W };
      struct ipc_request_msg vreq;
      struct ipc_reply_msg vresp;
      memset(&vreq, 0, sizeof(vreq));
      vreq.tag = 1;
      ipc_call_grant(race_cli, &vreq, &vresp, &g, 1);
      exit(0);
    }
    if(iter & 1)
      pause(1);
    kill(v);
    wait(0);
  }

  memset(&req, 0, sizeof(req));
  req.tag = 99;
  ASSERT_EQ(ipc_call(race_cli, &req, &resp), EIPC_OK, "race srv still alive after kills");
  ipc_close(race_cli);
  wait(&st);
  ASSERT_EQ(st, 0, "race srv exit");
  printf("OK\n");
}

// 11. Test CAP_GRANT_W port liveness across zero-client windows, pipe EOF when
//     grant_w_refs == 0, early crash EIPC_DEAD & notify reset
static void
test_cap_grant_rw_supervisor_isolation(void)
{
  printf("[11/15] testing CAP_GRANT_W port liveness, zero-client survival & notify reset... ");

  int factory = ipc_ep_create();
  ASSERT_EQ(factory >= 0, 1, "create factory");

  int gw_cap = ipc_cap_mint(factory, CAP_GRANT_W, 0);
  ASSERT_EQ(gw_cap >= 0, 1, "mint pure CAP_GRANT_W");
  ASSERT_EQ(ipc_cap_mint(gw_cap, CAP_R, 0), EIPC_PERM, "GRANT_W cannot mint CAP_R");
  ASSERT_EQ(ipc_cap_mint(gw_cap, CAP_GRANT_R, 0), EIPC_PERM, "GRANT_W cannot mint CAP_GRANT_R");
  int gw_sub = ipc_cap_mint(gw_cap, CAP_W, 0x55AAULL);
  ASSERT_EQ(gw_sub >= 0, 1, "GRANT_W can mint CAP_W");
  ASSERT_EQ(ipc_close(gw_sub), EIPC_OK, "close gw_sub");
  ASSERT_EQ(ipc_close(gw_cap), EIPC_OK, "close gw_cap");

  int gr_cap = ipc_cap_mint(factory, CAP_GRANT_R, 0);
  ASSERT_EQ(gr_cap >= 0, 1, "mint pure CAP_GRANT_R");
  ASSERT_EQ(ipc_cap_mint(gr_cap, CAP_W, 0), EIPC_PERM, "GRANT_R cannot mint CAP_W");
  ASSERT_EQ(ipc_cap_mint(gr_cap, CAP_N, 0), EIPC_PERM, "GRANT_R cannot mint CAP_N");
  ASSERT_EQ(ipc_cap_mint(gr_cap, CAP_GRANT_W, 0), EIPC_PERM, "GRANT_R cannot mint CAP_GRANT_W");
  int gr_sub = ipc_cap_mint(gr_cap, CAP_R, 0);
  ASSERT_EQ(gr_sub >= 0, 1, "GRANT_R can mint CAP_R");
  ASSERT_EQ(ipc_cap_mint(factory, CAP_R, 0), EIPC_BUSY, "duplicate CAP_R via factory rejected");
  ASSERT_EQ(ipc_close(gr_sub), EIPC_OK, "close gr_sub");
  ASSERT_EQ(ipc_close(gr_cap), EIPC_OK, "close gr_cap");

  struct ipc_request_msg req;
  struct ipc_msg msg;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&msg, 0, sizeof(msg));
  memset(&resp, 0, sizeof(resp));
  req.tag = 0x101;

  int cli = ipc_cap_mint(factory, CAP_W, 0x1234ULL);
  ASSERT_EQ(cli >= 0, 1, "factory mints CAP_W");
  ASSERT_EQ(ipc_send(cli, &req), EIPC_DEAD, "send EIPC_DEAD with no receiver");
  ASSERT_EQ(ipc_call(cli, &req, &resp), EIPC_DEAD, "call EIPC_DEAD with no receiver");
  ASSERT_EQ(ipc_notify(cli, 0x1ULL), EIPC_PERM, "CAP_W without CAP_N cannot notify");
  ASSERT_EQ(ipc_close(cli), EIPC_OK, "close cli");

  int ncap = ipc_cap_mint(factory, CAP_N, 0);
  ASSERT_EQ(ncap >= 0, 1, "factory mints CAP_N");
  ASSERT_EQ(ipc_notify(ncap, 0x1ULL), EIPC_DEAD, "notify EIPC_DEAD with no receiver");
  ASSERT_EQ(ipc_send(ncap, &req), EIPC_PERM, "CAP_N cannot send");
  ASSERT_EQ(ipc_call(ncap, &req, &resp), EIPC_PERM, "CAP_N cannot call");
  ASSERT_EQ(ipc_close(ncap), EIPC_OK, "close ncap");

  // Part A: Pipe-style EOF when grant_w_refs == 0 (even while CAP_GRANT_R stays open).
  int gr_eof = ipc_cap_mint(factory, CAP_GRANT_R, 0);
  int srv_eof = ipc_cap_mint(factory, CAP_R, 0);
  int wn_cap = ipc_cap_mint(factory, CAP_W | CAP_N, 0);
  int n_only = ipc_cap_mint(factory, CAP_N, 0);
  ASSERT_EQ(gr_eof >= 0 && srv_eof >= 0 && wn_cap >= 0 && n_only >= 0, 1,
            "mint pipe-EOF test caps");
  ASSERT_EQ(ipc_close(factory), EIPC_OK, "close factory dropping grant_w_refs to 0");
  ASSERT_EQ(ipc_close(wn_cap), EIPC_OK, "close CAP_W|CAP_N");

  int pid_n = fork();
  if(pid_n == 0){
    pause(1);
    ASSERT_EQ(ipc_notify(n_only, 0x55ULL), EIPC_OK, "CAP_N-only child notify");
    pause(1);
    ipc_close(n_only);
    exit(0);
  }
  ASSERT_EQ(ipc_close(n_only), EIPC_OK, "parent close n_only");
  ASSERT_EQ(ipc_recv(srv_eof, &msg), EIPC_OK, "recv woken by CAP_N-only child");
  ASSERT_EQ(msg.type, IPC_MSG_NOTIFY, "CAP_N-only notify type");
  ASSERT_EQ(msg.notify, 0x55ULL, "CAP_N-only notify bits");
  ASSERT_EQ(ipc_recv(srv_eof, &msg), EIPC_DEAD,
            "recv wakes EIPC_DEAD when last CAP_N closes with grant_w_refs==0");
  ASSERT_EQ(ipc_recv(srv_eof, &msg), EIPC_DEAD,
            "recv returns immediate EIPC_DEAD while only CAP_GRANT_R remains");
  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "CAP_N-only child exit");
  ASSERT_EQ(ipc_close(srv_eof), EIPC_OK, "close srv_eof");
  ASSERT_EQ(ipc_close(gr_eof), EIPC_OK, "close gr_eof");

  // Part B: Resident service port stays blocked in ipc_recv() across zero-client
  // windows (send_refs == 0) while any CAP_GRANT_W authority remains open, and
  // wakes with EIPC_DEAD immediately once the last CAP_GRANT_W also closes.
  int port_sup = ipc_ep_create();
  ASSERT_EQ(port_sup >= 0, 1, "create pure control-plane port_sup");
  struct cap_grant_spec pspec = { port_sup, CAP_R, 0 };
  int port_srv = -1;
  if(fork_with_caps(&pspec, 1, &port_srv) == 0){
    int seen = 0;
    for(;;){
      struct ipc_msg m;
      struct ipc_reply_msg r;
      memset(&m, 0, sizeof(m));
      memset(&r, 0, sizeof(r));
      int rc = ipc_recv(port_srv, &m);
      if(rc == EIPC_DEAD)
        break;
      ASSERT_EQ(rc, EIPC_OK, "port_srv recv across zero-client window");
      seen++;
      if(m.type == IPC_MSG_NOTIFY){
        ASSERT_EQ(m.notify, 0x88ULL, "port_srv notify across zero-client window");
        continue;
      }
      ASSERT_EQ(m.type, IPC_MSG_REQUEST, "port_srv request type");
      r.status = seen * 11;
      r.data[0] = m.req.badge;
      ASSERT_EQ(ipc_reply(m.req.rcvid, &r), EIPC_OK, "port_srv reply");
    }
    ASSERT_EQ(seen, 4, "port_srv served all 4 events before final CAP_GRANT_W close");
    ASSERT_EQ(ipc_close(port_srv), EIPC_OK, "close port_srv");
    exit(0);
  }

  // Window 1: zero CAP_W/CAP_N exist at boot; server must stay blocked in ipc_recv().
  pause(2);
  int cli1 = ipc_cap_mint(port_sup, CAP_W, 0x101ULL);
  ASSERT_EQ(cli1 >= 0, 1, "mint cli1 after boot zero-client window");
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = 0xA1;
  ASSERT_EQ(ipc_call(cli1, &req, &resp), EIPC_OK, "cli1 call after boot zero-client window");
  ASSERT_EQ(resp.status, 11, "cli1 reply status");
  ASSERT_EQ(resp.data[0], 0x101ULL, "cli1 badge");
  ASSERT_EQ(ipc_close(cli1), EIPC_OK, "close cli1 dropping send_refs to 0");

  // Window 2: last CAP_W closed while grant_w_refs == 1; server must survive disconnect!
  pause(2);
  int cli2 = ipc_cap_mint(port_sup, CAP_W, 0x202ULL);
  ASSERT_EQ(cli2 >= 0, 1, "mint cli2 after zero-client disconnect window");
  req.tag = 0xA2;
  ASSERT_EQ(ipc_call(cli2, &req, &resp), EIPC_OK, "cli2 call after disconnect window");
  ASSERT_EQ(resp.status, 22, "cli2 reply status");
  ASSERT_EQ(resp.data[0], 0x202ULL, "cli2 badge");
  ASSERT_EQ(ipc_close(cli2), EIPC_OK, "close cli2 dropping send_refs to 0");

  // Window 3: ephemeral CAP_N notification across zero-client window.
  pause(1);
  int ncap2 = ipc_cap_mint(port_sup, CAP_N, 0);
  ASSERT_EQ(ncap2 >= 0, 1, "mint ephemeral ncap2");
  ASSERT_EQ(ipc_notify(ncap2, 0x88ULL), EIPC_OK, "notify across zero-client window");
  ASSERT_EQ(ipc_close(ncap2), EIPC_OK, "close ncap2 dropping send_refs to 0");

  // Window 4: delegated scoped CAP_GRANT_W keeps port alive after port_sup closes,
  // and closing the final CAP_GRANT_W wakes BLOCKED_RECV server with EIPC_DEAD.
  int scoped_broker = ipc_cap_mint(port_sup, CAP_GRANT_W, 0x303ULL);
  ASSERT_EQ(scoped_broker >= 0, 1, "mint delegated scoped CAP_GRANT_W");
  ASSERT_EQ(ipc_close(port_sup), EIPC_OK, "close port_sup leaving scoped_broker");
  pause(1);
  int cli3 = ipc_cap_mint(scoped_broker, CAP_W, 0x303ULL);
  ASSERT_EQ(cli3 >= 0, 1, "mint cli3 from surviving scoped_broker");
  req.tag = 0xA3;
  ASSERT_EQ(ipc_call(cli3, &req, &resp), EIPC_OK, "cli3 call via surviving scoped_broker");
  ASSERT_EQ(resp.status, 44, "cli3 reply status");
  ASSERT_EQ(resp.data[0], 0x303ULL, "cli3 badge");
  ASSERT_EQ(ipc_close(cli3), EIPC_OK, "close cli3 dropping send_refs to 0");
  pause(1);
  ASSERT_EQ(ipc_close(scoped_broker), EIPC_OK,
            "close last CAP_GRANT_W wakes blocked server with EIPC_DEAD");
  wait(&st);
  ASSERT_EQ(st, 0, "port_srv exited cleanly on EIPC_DEAD");

  // Part C: Pure control-plane supervisor (CAP_GRANT_R | CAP_GRANT_W, zero permanent
  // CAP_W) early-crash EIPC_DEAD & stale notify_pending reset across restart.
  int sup = ipc_ep_create();
  ASSERT_EQ(sup >= 0, 1, "create pure control-plane supervisor ep");
  ASSERT_EQ(ipc_recv(sup, &msg), EIPC_PERM, "pure supervisor cap cannot recv");
  ASSERT_EQ(ipc_call(sup, &req, &resp), EIPC_PERM, "pure supervisor cap cannot call directly");

  int ping_cap = ipc_cap_mint(sup, CAP_W, 0);
  ASSERT_EQ(ping_cap >= 0, 1, "mint ephemeral ping CAP_W");
  ASSERT_EQ(ipc_call(ping_cap, &req, &resp), EIPC_DEAD, "ping call EIPC_DEAD with no server");

  // Early-crash test: child receives sole CAP_R via ipc_cap_grant and exits without ipc_recv().
  struct cap_grant_spec espec = { sup, CAP_R, 0 };
  int early_srv = -1;
  if(fork_with_caps(&espec, 1, &early_srv) == 0){
    pause(2);
    exit(0);
  }
  ASSERT_EQ(ipc_call(ping_cap, &req, &resp), EIPC_DEAD,
            "sendq waiter wakes EIPC_DEAD on early server death");
  ASSERT_EQ(ipc_close(ping_cap), EIPC_OK, "close ephemeral ping_cap");
  wait(&st);
  ASSERT_EQ(st, 0, "early-death child exit");

  // Stale notify_pending must be cleared when sole CAP_R closes.
  int srv_stale = ipc_cap_mint(sup, CAP_R, 0);
  int n_stale = ipc_cap_mint(sup, CAP_N, 0);
  ASSERT_EQ(srv_stale >= 0 && n_stale >= 0, 1, "mint stale caps");
  ASSERT_EQ(ipc_notify(n_stale, 0xBEEFULL), EIPC_OK, "queue notification on live receiver");
  ASSERT_EQ(ipc_close(n_stale), EIPC_OK, "close n_stale");
  ASSERT_EQ(ipc_close(srv_stale), EIPC_OK, "close sole CAP_R clears notify_pending");

  // Respawn fresh server on the same endpoint while send_refs == 0, then ping via minted CAP_W.
  int srv2 = -1;
  if(fork_with_caps(&espec, 1, &srv2) == 0){
    struct ipc_msg m;
    struct ipc_reply_msg r;
    memset(&m, 0, sizeof(m));
    memset(&r, 0, sizeof(r));
    ASSERT_EQ(ipc_recv(srv2, &m), EIPC_OK, "restarted srv2 recv with zero permanent CAP_W");
    ASSERT_EQ(m.type, IPC_MSG_REQUEST, "no stale notify leaked across restart");
    ASSERT_EQ(m.req.tag, 0x777ULL, "restarted srv2 tag");
    r.status = 42;
    ASSERT_EQ(ipc_reply(m.req.rcvid, &r), EIPC_OK, "restarted srv2 reply");
    ipc_close(srv2);
    exit(0);
  }
  pause(1);
  int ping2 = ipc_cap_mint(sup, CAP_W, 0);
  ASSERT_EQ(ping2 >= 0, 1, "mint ephemeral ping2 CAP_W");
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = 0x777ULL;
  ASSERT_EQ(ipc_call(ping2, &req, &resp), EIPC_OK, "ephemeral ping to restarted server");
  ASSERT_EQ(resp.status, 42, "restarted server reply status");
  wait(&st);
  ASSERT_EQ(st, 0, "srv2 exit");

  ASSERT_EQ(ipc_call(ping2, &req, &resp), EIPC_DEAD, "EIPC_DEAD again after srv2 exits");
  ASSERT_EQ(ipc_close(ping2), EIPC_OK, "close ping2");
  ASSERT_EQ(ipc_close(sup), EIPC_OK, "close sup");
  printf("OK\n");
}

// 12. Test procd atomic FROZEN pre-start assembly (proc_fork_cfg), PM syscall
//     privilege isolation, unique CAP_R enforcement, badge monotonicity & rollback
static void
test_frozen_ipc_cap_grant_and_abort(void)
{
  printf("[12/15] testing procd FROZEN assembly, unique CAP_R & rollback... ");

  // Direct privileged task/PM kernel primitives must be rejected for user apps.
  ASSERT_EQ(fork_frozen(0, 0), -1, "unprivileged direct fork_frozen rejected");
  ASSERT_EQ(fork_frozen(0, FORK_CLEAN_CAPS), -1, "unprivileged direct FORK_CLEAN_CAPS rejected");
  ASSERT_EQ(proc_create(), -1, "unprivileged direct proc_create rejected");
  ASSERT_EQ(proc_resume(1, 0), -1, "unprivileged proc_resume rejected");
  ASSERT_EQ(proc_abort(1), -1, "unprivileged proc_abort rejected");
  ASSERT_EQ(proc_kill(1), -1, "unprivileged proc_kill rejected");
  struct proc_priv ppriv;
  memset(&ppriv, 0, sizeof(ppriv));
  ppriv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_TASK | SYSCALL_MASK_PM;
  ASSERT_EQ(proc_set_priv(getpid(), &ppriv), -1, "unprivileged proc_set_priv rejected");
  ASSERT_EQ(proc_set_tier(0, 10), -1, "unprivileged self proc_set_tier rejected");
  ASSERT_EQ(proc_set_tier(1, 10), -1, "unprivileged remote proc_set_tier rejected");

  ASSERT_EQ(proc_fork_cfg(0x2, 0, 0, 0), -1, "proc_fork_cfg invalid flag rejected");
  ASSERT_EQ(proc_fork_cfg(0x40, 0, 0, 0), -1, "proc_fork_cfg unknown flag rejected");
  ASSERT_EQ(proc_fork_cfg(0, -1, 0, 0), -1, "proc_fork_cfg negative tier rejected");
  ASSERT_EQ(proc_fork_cfg(0, PROC_TIER_SVC_MIN, 0, 0), -1, "proc_fork_cfg svc tier rejected");

  int raw = ipc_ep_create();
  int sup = ipc_cap_mint(raw, CAP_W | CAP_GRANT_R | CAP_GRANT_W, 0);
  int gr_only = ipc_cap_mint(raw, CAP_GRANT_R, 0);
  int gw_only = ipc_cap_mint(raw, CAP_GRANT_W, 0);
  int scoped_gw = ipc_cap_mint(raw, CAP_GRANT_W, 0x1111ULL);
  ASSERT_EQ(ipc_close(raw), EIPC_OK, "close raw target ep");

  int echo_raw = ipc_ep_create();
  int echo_srv = ipc_cap_mint(echo_raw, CAP_R, 0);

  ASSERT_EQ(ipc_cap_grant(0, getpid(), sup, CAP_W, 0, 0), -1,
            "unprivileged direct ipc_cap_grant rejected");
  ASSERT_EQ(pm_bind(echo_srv, PM_NOTIFY_EXIT), -1,
            "unprivileged pm_bind rejected");

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = 0x555;
  ASSERT_EQ(ipc_call(sup, &req, &resp), EIPC_DEAD, "target receiver==0 before spawn");

  // Invalid capability derivations via proc_fork_cfg must fail and roll back cleanly.
  struct pm_cap_spec bad0 = { sup, 0, 0, "" };
  ASSERT_EQ(proc_fork_cfg(FORK_CLEAN_CAPS, 0, &bad0, 1), -1, "rights=0 rejected");
  struct pm_cap_spec bad1 = { gw_only, CAP_R, 0, "" };
  ASSERT_EQ(proc_fork_cfg(FORK_CLEAN_CAPS, 0, &bad1, 1), -1, "GRANT_W -> CAP_R rejected");
  struct pm_cap_spec bad2 = { gr_only, CAP_W, 0, "" };
  ASSERT_EQ(proc_fork_cfg(FORK_CLEAN_CAPS, 0, &bad2, 1), -1, "GRANT_R -> CAP_W rejected");
  struct pm_cap_spec bad3 = { scoped_gw, CAP_W, 0x2222ULL, "" };
  ASSERT_EQ(proc_fork_cfg(FORK_CLEAN_CAPS, 0, &bad3, 1), -1, "badge forgery rejected");

  // Atomic rollback check: spec[0] installs sole CAP_R on sup, then spec[1] fails
  // (duplicate CAP_R or duplicate capability name). procd must synchronously
  // abort the FROZEN child, leave zero zombie children, and release CAP_R!
  struct pm_cap_spec dup_r[2] = {
    { sup, CAP_R, 0, "child.srv" },
    { sup, CAP_R, 0, "child.srv2" },
  };
  ASSERT_EQ(proc_fork_cfg(FORK_CLEAN_CAPS, 0, dup_r, 2), -1, "duplicate CAP_R rejected");
  int st = 0;
  ASSERT_EQ(wait(&st), -1, "aborted FROZEN child leaves no zombie");
  ASSERT_EQ(ipc_call(sup, &req, &resp), EIPC_DEAD, "CAP_R released on duplicate CAP_R rollback");

  struct pm_cap_spec dup_name[2] = {
    { sup,      CAP_R, 0,         "child.srv" },
    { echo_raw, CAP_W, 0xCAFEULL, "child.srv" },
  };
  ASSERT_EQ(proc_fork_cfg(FORK_CLEAN_CAPS, 0, dup_name, 2), -1,
            "duplicate cap name in FROZEN child rejected");
  ASSERT_EQ(wait(&st), -1, "duplicate-name aborted child leaves no zombie");
  ASSERT_EQ(ipc_call(sup, &req, &resp), EIPC_DEAD, "CAP_R released on duplicate-name rollback");

  // Valid FORK_CLEAN_CAPS spawn with sole CAP_R + badged CAP_W + CAP_NAME_PROCD.
  struct pm_cap_spec good_specs[2] = {
    { sup,      CAP_R, 0,         "child.srv" },
    { echo_raw, CAP_W, 0xCAFEULL, "child.echo" },
  };
  int pid = proc_fork_cfg(FORK_CLEAN_CAPS, 0, good_specs, 2);
  ASSERT_EQ(pid >= 0, 1, "proc_fork_cfg clean child");
  if(pid == 0){
    // FORK_CLEAN_CAPS: only the 2 explicitly granted slots (0 and 1) exist.
    for(int s = 2; s < NOIPC; s++){
      if(ipc_close(s) != EIPC_INVAL)
        exit(10 + s);
    }
    int srv_slot = ipc_cap_find("child.srv");
    int cli_slot = ipc_cap_find("child.echo");
    if(srv_slot != 0 || cli_slot != 1)
      exit(30);

    struct ipc_msg m;
    struct ipc_reply_msg r;
    memset(&m, 0, sizeof(m));
    memset(&r, 0, sizeof(r));
    if(ipc_recv(srv_slot, &m) != EIPC_OK ||
       m.type != IPC_MSG_REQUEST || m.req.tag != 0x777ULL)
      exit(31);
    if(ipc_recv(cli_slot, &m) != EIPC_PERM)
      exit(32);
    r.status = 99;
    if(ipc_reply(m.req.rcvid, &r) != EIPC_OK)
      exit(33);

    struct ipc_request_msg ping;
    memset(&ping, 0, sizeof(ping));
    ping.tag = 0x888ULL;
    ping.badge = 0xDEADULL;
    if(ipc_send(cli_slot, &ping) != EIPC_OK)
      exit(34);

    if(ipc_close(cli_slot) != EIPC_OK || ipc_close(srv_slot) != EIPC_OK)
      exit(35);
    exit(0);
  }

  ASSERT_EQ(ipc_cap_mint(sup, CAP_R, 0), EIPC_BUSY, "mint second CAP_R rejected EIPC_BUSY");

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = 0x777ULL;
  ASSERT_EQ(ipc_call(sup, &req, &resp), EIPC_OK, "RPC to child via granted CAP_R");
  ASSERT_EQ(resp.status, 99, "child reply status");

  struct ipc_msg em;
  memset(&em, 0, sizeof(em));
  ASSERT_EQ(ipc_recv(echo_srv, &em), EIPC_OK, "parent recv badged ping from child");
  ASSERT_EQ(em.type, IPC_MSG_REQUEST, "badged ping type");
  ASSERT_EQ(em.req.tag, 0x888ULL, "badged ping tag");
  ASSERT_EQ(em.req.badge, 0xCAFEULL, "granted CAP_W unforgeable badge stamped");
  ASSERT_EQ(ipc_close(echo_srv), EIPC_OK, "close echo_srv");
  ASSERT_EQ(ipc_close(echo_raw), EIPC_OK, "close echo_raw");

  ASSERT_EQ(wait(&st), pid, "wait FROZEN-assembled child");
  ASSERT_EQ(st, 0, "child exit");
  ASSERT_EQ(ipc_call(sup, &req, &resp), EIPC_DEAD, "target receiver==0 again after child exits");

  int recovered_r = ipc_cap_mint(gr_only, CAP_R, 0);
  ASSERT_EQ(recovered_r >= 0, 1, "CAP_R remintable after child exit");
  ASSERT_EQ(ipc_close(recovered_r), EIPC_OK, "close recovered_r");

  ASSERT_EQ(ipc_close(scoped_gw), EIPC_OK, "close scoped_gw");
  ASSERT_EQ(ipc_close(gr_only), EIPC_OK, "close gr_only");
  ASSERT_EQ(ipc_close(gw_only), EIPC_OK, "close gw_only");
  ASSERT_EQ(ipc_close(sup), EIPC_OK, "close sup");
  printf("OK\n");
}

// 13. Regression test for AUD-02 (same-endpoint restart receiver_epoch ABA) &
//     AUD-07 (kexec cancels BLOCKED_REPLY callers and advances receiver_epoch)
static void
test_aud02_restart_epoch_aba(void)
{
  printf("[13/15] testing AUD-02 restart receiver_epoch ABA & kexec teardown... ");

  // Part A: Tight SMP race between worker closing sole CAP_R and supervisor
  // minting successor CAP_R + delivering notifications on the SAME ep.
  int ep = ipc_ep_create();
  int sup_n = ipc_cap_mint(ep, CAP_N, 0);

  int done_raw = ipc_ep_create();
  int done_srv = ipc_cap_mint(done_raw, CAP_R, 0);

  struct ipc_msg rmsg;
  struct ipc_request_msg m;
  struct ipc_reply_msg r;
  int st = 0;
  // Separate done_raw barrier tightens the remint vs. ipc_close(0) race.
  const int ITERS = 48;
  for(int iter = 0; iter < ITERS; iter++){
    struct pm_cap_spec wspecs[2] = {
      { ep,       CAP_R, 0, "" },
      { done_raw, CAP_W, 0, "" },
    };
    int wpid = proc_fork_cfg(FORK_CLEAN_CAPS, PROC_TIER_FREE, wspecs, 2);
    ASSERT_EQ(wpid >= 0, 1, "AUD-02 proc_fork_cfg worker");
    if(wpid == 0){
      struct ipc_request_msg wm;
      memset(&wm, 0, sizeof(wm));
      wm.tag = (uint64)iter;
      // Slot 0 = granted CAP_R on ep, slot 1 = granted CAP_W on done_raw.
      if(ipc_send(1, &wm) != EIPC_OK)
        exit(1);
      if((iter & 3) == 0)
        for(volatile int k = 0; k < 150; k++) ;
      if(ipc_close(0) != EIPC_OK)
        exit(2);
      if(ipc_send(1, &wm) != EIPC_OK)
        exit(3);
      ipc_close(1);
      exit(0);
    }

    ASSERT_EQ(ipc_recv(done_srv, &rmsg), EIPC_OK, "parent wait srv1 ready");
    // Spin until the exact moment worker's ipc_close(0) clears ep->receiver = 0
    // (while worker may still be racing in teardown).
    while(ipc_notify(sup_n, 1ULL) != EIPC_DEAD)
      ;

    int srv2 = ipc_cap_mint(ep, CAP_R, 0);
    ASSERT_EQ(srv2 >= 0, 1, "parent mint successor srv2 on same ep");
    ASSERT_EQ(ipc_notify(sup_n, 2ULL), EIPC_OK, "notify successor srv2 on same ep");

    // Wait until worker's ipc_close(0) has fully returned.
    ASSERT_EQ(ipc_recv(done_srv, &rmsg), EIPC_OK, "parent wait worker close complete");

    ASSERT_EQ(ipc_recv(srv2, &rmsg), EIPC_OK, "recv notification on surviving srv2");
    ASSERT_EQ(rmsg.type, IPC_MSG_NOTIFY, "srv2 notify type");
    ASSERT_EQ(rmsg.notify, 2ULL, "srv2 notify bit");
    ASSERT_EQ(ipc_close(srv2), EIPC_OK, "parent close srv2");

    ASSERT_EQ(wait(&st), wpid, "reap AUD-02 worker");
    ASSERT_EQ(st, 0, "AUD-02 worker clean exit");
  }

  ipc_close(done_srv);
  ipc_close(done_raw);
  ipc_close(sup_n);
  ipc_close(ep);

  // Part B: Server holding CAP_R + unanswered BLOCKED_REPLY caller calls
  // exec("echo"): caller must wake with EIPC_DEAD, and once the exec'd child
  // exits, the endpoint cleanly accepts a new CAP_R receiver generation.
  int exec_ep = ipc_ep_create();
  int exec_cli = ipc_cap_mint(exec_ep, CAP_W, 0);
  struct cap_grant_spec xspec = { exec_ep, CAP_R, 0 };
  int xsrv = -1;
  if(fork_with_caps(&xspec, 1, &xsrv) == 0){
    struct ipc_msg xmsg;
    ASSERT_EQ(ipc_recv(xsrv, &xmsg), EIPC_OK, "pre-exec accept caller into BLOCKED_REPLY");
    // Replace image via exec() WITHOUT replying or closing xsrv!
    close(1);
    char *eargv[] = { "echo", 0 };
    exec("echo", eargv);
    exit(2);
  }

  memset(&m, 0, sizeof(m));
  memset(&r, 0, sizeof(r));
  m.tag = 0x999;
  ASSERT_EQ(ipc_call(exec_cli, &m, &r), EIPC_DEAD, "kexec cancels orphan BLOCKED_REPLY caller");
  wait(&st);
  ASSERT_EQ(st, 0, "exec server clean exit");

  int probe_r = ipc_cap_mint(exec_ep, CAP_R, 0);
  ASSERT_EQ(probe_r >= 0, 1, "mint successor CAP_R after exec child exit");
  ipc_close(exec_cli);
  ipc_close(exec_ep);
  ASSERT_EQ(ipc_recv(probe_r, &rmsg), EIPC_DEAD, "successor CAP_R clean EOF");
  ipc_close(probe_r);

  printf("OK\n");
}

#define TOPO_CHECK(cond, code) do { if(!(cond)) exit(code); } while(0)

static int
query_pid_tier(int pid)
{
  static struct pm_proc_info tier_plist[NPROC];
  int n = proclist(tier_plist, NPROC);
  if(n < 0)
    return -1;
  for(int i = 0; i < n; i++){
    if(tier_plist[i].pid == pid)
      return tier_plist[i].tier;
  }
  return -1;
}

static int
query_self_tier(void)
{
  return query_pid_tier(getpid());
}

// 14. Test process-bound dependency topology tiers (pre-start write-once
//     proc_fork_cfg / proc_set_tier isolation, EIPC_TOPO truncation on self/
//     lateral/upward calls, CAP_N upward notification freedom, and live vfsd
//     tier=110 boundary)
static void
test_ipc_topology_tier_truncation(void)
{
  printf("[14/15] testing IPC dependency topology tier truncation... ");

  // Ordinary user processes start untiered (PROC_TIER_FREE == 0) and may only
  // assign a write-once tier in [1, PROC_TIER_USER_MAX] (1..99) to a pre-start
  // child via procd's proc_fork_cfg(). Direct proc_set_tier() is forbidden.
  ASSERT_EQ(query_self_tier(), PROC_TIER_FREE, "user process default tier == 0");

  // Untiered self-call on an endpoint owned by the caller must fail with
  // EIPC_BUSY instead of blocking forever on its own receive queue.
  int self_ep = ipc_ep_create();
  ASSERT_EQ(self_ep >= 0, 1, "self-call endpoint create");
  int self_r = ipc_cap_mint(self_ep, CAP_R, 0);
  ASSERT_EQ(self_r >= 0, 1, "self-call mint CAP_R");
  int self_w = ipc_cap_mint(self_ep, CAP_W, 0);
  ASSERT_EQ(self_w >= 0, 1, "self-call mint CAP_W");
  struct ipc_request_msg self_req;
  struct ipc_reply_msg self_rep;
  memset(&self_req, 0, sizeof(self_req));
  memset(&self_rep, 0, sizeof(self_rep));
  ASSERT_EQ(ipc_send(self_w, &self_req), EIPC_BUSY, "untiered self-send rejected EIPC_BUSY");
  ASSERT_EQ(ipc_call(self_w, &self_req, &self_rep), EIPC_BUSY, "untiered self-call rejected EIPC_BUSY");
  ASSERT_EQ(ipc_close(self_w), EIPC_OK, "self-call close CAP_W");
  ASSERT_EQ(ipc_close(self_r), EIPC_OK, "self-call close CAP_R");
  ASSERT_EQ(ipc_close(self_ep), EIPC_OK, "self-call close factory");
  ASSERT_EQ(ipc_close(self_w), EIPC_INVAL, "self-call CAP_W slot released");
  ASSERT_EQ(ipc_close(self_r), EIPC_INVAL, "self-call CAP_R slot released");
  ASSERT_EQ(ipc_close(self_ep), EIPC_INVAL, "self-call factory slot released");

  ASSERT_EQ(proc_set_tier(0, 10), -1, "direct self proc_set_tier(0, 10) rejected");
  ASSERT_EQ(proc_set_tier(getpid(), 10), -1, "direct self proc_set_tier(getpid(), 10) rejected");
  ASSERT_EQ(proc_set_tier(0, PROC_TIER_FREE), -1, "tier == 0 rejected");
  ASSERT_EQ(proc_set_tier(0, -1), -1, "negative proc tier rejected");
  ASSERT_EQ(proc_set_tier(0, PROC_TIER_MAX + 1), -1, "overflow proc tier rejected");
  ASSERT_EQ(proc_set_tier(0, PROC_TIER_SVC_MIN), -1, "user setting service tier 100 rejected");
  ASSERT_EQ(proc_set_tier(0, 110), -1, "user setting vfsd tier 110 rejected");
  ASSERT_EQ(proc_set_tier(0, PROC_TIER_MAX), -1, "user setting max service tier rejected");
  ASSERT_EQ(proc_set_tier(-5, 10), -1, "negative pid rejected");
  ASSERT_EQ(proc_set_tier(1, 10), -1, "setting init (non-child) tier rejected");

  // Direct proc_set_tier(child_pid, tier) must also be rejected for ordinary users.
  int free_child = fork();
  ASSERT_EQ(free_child >= 0, 1, "fork free_child");
  if(free_child == 0){
    pause(3);
    exit(0);
  }
  pause(1);
  ASSERT_EQ(proc_set_tier(free_child, 15), -1, "direct set_tier on running child rejected");
  int st = 0;
  wait(&st);
  ASSERT_EQ(st, 0, "free_child clean exit");

  // Build 3-layer process DAG:
  //   Untiered Client (parent, tier 0) -> Mid (tier 15) -> Leaf (tier 25),
  //   plus Sibling (tier 15) and Dead endpoint (no receiver).
  int mid_ep = ipc_ep_create();
  int sib_ep = ipc_ep_create();
  int leaf_ep = ipc_ep_create();
  int dead_ep = ipc_ep_create();
  int up_ep = ipc_ep_create();

  int up_recv = ipc_cap_mint(up_ep, CAP_R, 0);
  ASSERT_EQ(up_recv >= 0, 1, "parent mint untiered up_recv");
  int mid_cli = ipc_cap_mint(mid_ep, CAP_W, 0x15);
  int sib_pin = ipc_cap_mint(sib_ep, CAP_W, 0);
  int leaf_pin = ipc_cap_mint(leaf_ep, CAP_W, 0);

  // Spawn Sibling process at tier 15 (stays alive until sib_pin closes -> EIPC_DEAD).
  struct cap_grant_spec sib_spec = { sib_ep, CAP_R, 0 };
  int sib_r = -1;
  if(fork_with_caps_tiered(&sib_spec, 1, &sib_r, 15) == 0){
    TOPO_CHECK(query_self_tier() == 15, 10);
    // Write-once: neither direct proc_set_tier nor proc_fork_cfg re-tiering is allowed!
    TOPO_CHECK(proc_set_tier(0, 15) == -1, 11);
    TOPO_CHECK(proc_set_tier(getpid(), 20) == -1, 12);
    TOPO_CHECK(proc_fork_cfg(0, 14, 0, 0) == -1, 13);
    struct ipc_msg smsg;
    int rc = ipc_recv(sib_r, &smsg);
    TOPO_CHECK(rc == EIPC_DEAD, 14);
    ipc_close(sib_r);
    exit(0);
  }

  // Spawn Leaf process at tier 25: tests upward truncation (25->15, 25->untiered(0)),
  // EIPC_DEAD precedence on dead_ep, and legal upward CAP_N notification.
  struct cap_grant_spec leaf_specs[5] = {
    { leaf_ep, CAP_R, 0 },
    { mid_ep,  CAP_W, 0x2515 },
    { up_ep,   CAP_W, 0x2500 },
    { up_ep,   CAP_N, 0 },
    { dead_ep, CAP_W, 0 },
  };
  int leaf_slots[5];
  if(fork_with_caps_tiered(leaf_specs, 5, leaf_slots, 25) == 0){
    TOPO_CHECK(query_self_tier() == 25, 20);
    TOPO_CHECK(proc_set_tier(0, 25) == -1, 21);
    TOPO_CHECK(proc_set_tier(getpid(), 30) == -1, 22);
    TOPO_CHECK(proc_fork_cfg(0, 15, 0, 0) == -1, 23);

    struct ipc_msg lmsg;
    struct ipc_request_msg bad_req;
    struct ipc_reply_msg bad_rep, lrep;
    TOPO_CHECK(ipc_recv(leaf_slots[0], &lmsg) == EIPC_OK, 24);
    TOPO_CHECK(lmsg.type == IPC_MSG_REQUEST && lmsg.req.tag == 0x1525, 25);

    memset(&bad_req, 0, sizeof(bad_req));
    memset(&bad_rep, 0, sizeof(bad_rep));
    bad_req.tag = 0xBAD1;
    // Upward blocking calls/sends from tier 25 -> tier 15 must truncate with EIPC_TOPO.
    TOPO_CHECK(ipc_call(leaf_slots[1], &bad_req, &bad_rep) == EIPC_TOPO, 26);
    TOPO_CHECK(ipc_send(leaf_slots[1], &bad_req) == EIPC_TOPO, 27);
    // Upward blocking call/send to untiered parent process (tier 0) must also truncate!
    TOPO_CHECK(ipc_call(leaf_slots[2], &bad_req, &bad_rep) == EIPC_TOPO, 28);
    TOPO_CHECK(ipc_send(leaf_slots[2], &bad_req) == EIPC_TOPO, 29);
    // Endpoint with no CAP_R receiver must still return EIPC_DEAD before EIPC_TOPO.
    TOPO_CHECK(ipc_call(leaf_slots[4], &bad_req, &bad_rep) == EIPC_DEAD, 30);
    // Upward non-blocking ipc_notify (CAP_N) must succeed!
    TOPO_CHECK(ipc_notify(leaf_slots[3], 0xA5ULL) == EIPC_OK, 31);

    memset(&lrep, 0, sizeof(lrep));
    lrep.status = 0;
    lrep.data[0] = lmsg.req.data[0] + 0x2500;
    TOPO_CHECK(ipc_reply(lmsg.req.rcvid, &lrep) == EIPC_OK, 32);

    for(int i = 0; i < 5; i++)
      ipc_close(leaf_slots[i]);
    exit(0);
  }

  // Spawn Mid process at tier 15: tests self-call (15->15), lateral sibling call
  // (15->15) across ipc_call/ipc_call_grant/ipc_send, upward call
  // to untiered parent (15->0), and valid downward call (15->25).
  struct cap_grant_spec mid_specs[5] = {
    { mid_ep,  CAP_R, 0 },
    { mid_ep,  CAP_W, 0 },
    { sib_ep,  CAP_W, 0 },
    { up_ep,   CAP_W, 0 },
    { leaf_ep, CAP_W, 0x1525 },
  };
  int mid_slots[5];
  if(fork_with_caps_tiered(mid_specs, 5, mid_slots, 15) == 0){
    TOPO_CHECK(query_self_tier() == 15, 40);

    struct ipc_msg mmsg;
    struct ipc_request_msg dreq;
    struct ipc_reply_msg drep, mrep;
    TOPO_CHECK(ipc_recv(mid_slots[0], &mmsg) == EIPC_OK &&
               mmsg.type == IPC_MSG_REQUEST, 42);

    memset(&dreq, 0, sizeof(dreq));
    memset(&drep, 0, sizeof(drep));
    dreq.tag = 0xBAD2;
    uint64 dummy_word = 0x1234;
    struct ipc_grant g = { (uint64)&dummy_word, sizeof(dummy_word), IPC_GRANT_R };

    // Self-call (15 -> 15) truncated.
    TOPO_CHECK(ipc_call(mid_slots[1], &dreq, &drep) == EIPC_TOPO, 43);
    TOPO_CHECK(ipc_send(mid_slots[1], &dreq) == EIPC_TOPO, 44);
    // Lateral sibling call (15 -> 15) truncated across all blocking send variants.
    TOPO_CHECK(ipc_call(mid_slots[2], &dreq, &drep) == EIPC_TOPO, 45);
    TOPO_CHECK(ipc_call_grant(mid_slots[2], &dreq, &drep, &g, 1) == EIPC_TOPO, 46);
    TOPO_CHECK(ipc_send(mid_slots[2], &dreq) == EIPC_TOPO, 48);
    // Upward call to untiered parent process (15 -> 0) truncated.
    TOPO_CHECK(ipc_call(mid_slots[3], &dreq, &drep) == EIPC_TOPO, 49);
    TOPO_CHECK(ipc_send(mid_slots[3], &dreq) == EIPC_TOPO, 50);

    // Valid downward call (15 -> 25) succeeds.
    dreq.tag = 0x1525;
    dreq.data[0] = mmsg.req.data[0] + 0x150;
    TOPO_CHECK(ipc_call(mid_slots[4], &dreq, &drep) == EIPC_OK, 52);
    TOPO_CHECK(drep.status == 0, 53);

    memset(&mrep, 0, sizeof(mrep));
    mrep.status = 0;
    mrep.data[0] = drep.data[0] + 1;
    TOPO_CHECK(ipc_reply(mmsg.req.rcvid, &mrep) == EIPC_OK, 54);

    for(int i = 0; i < 5; i++)
      ipc_close(mid_slots[i]);
    exit(0);
  }

  ipc_close(mid_ep);
  ipc_close(sib_ep);
  ipc_close(leaf_ep);
  ipc_close(dead_ep);
  ipc_close(up_ep);
  ipc_close(leaf_pin);

  struct ipc_request_msg creq;
  struct ipc_msg nmsg;
  struct ipc_reply_msg cresp;
  memset(&creq, 0, sizeof(creq));
  memset(&cresp, 0, sizeof(cresp));
  creq.tag = 0x0115;
  creq.data[0] = 7;
  ASSERT_EQ(ipc_call(mid_cli, &creq, &cresp), EIPC_OK, "client (0) -> mid (15) -> leaf (25)");
  ASSERT_EQ(cresp.status, 0, "3-layer DAG status");
  ASSERT_EQ(cresp.data[0], 7 + 0x150 + 0x2500 + 1, "3-layer DAG payload");

  memset(&nmsg, 0, sizeof(nmsg));
  ASSERT_EQ(ipc_recv(up_recv, &nmsg), EIPC_OK, "parent recv upward CAP_N notify from leaf");
  ASSERT_EQ(nmsg.type, IPC_MSG_NOTIFY, "upward notify type");
  ASSERT_EQ(nmsg.notify, 0xA5ULL, "upward notify bitmask");

  ipc_close(mid_cli);
  ipc_close(sib_pin);
  ipc_close(up_recv);

  for(int i = 0; i < 3; i++){
    wait(&st);
    ASSERT_EQ(st, 0, "DAG child clean exit");
  }

  // Verify pre-start monotonic tier elevation across fork/proc_fork_cfg, user
  // domain ceiling (99 < procd 105 < vfsd 110), and service domain gate (< 100).
  ASSERT_EQ(proc_fork_cfg(0, PROC_TIER_SVC_MIN, 0, 0), -1, "remote service tier 100 rejected");
  int bg_pid = proc_fork_cfg(0, PROC_TIER_USER_MAX, 0, 0);
  ASSERT_EQ(bg_pid >= 0, 1, "proc_fork_cfg boot_gate child");
  if(bg_pid == 0){
    TOPO_CHECK(query_self_tier() == PROC_TIER_USER_MAX, 59);
    TOPO_CHECK(proc_set_tier(0, PROC_TIER_USER_MAX) == -1, 60);
    // Lowering tier (99 -> 50) or crossing service ceiling (99 -> 100) is rejected,
    // while keeping/elevating monotonically (99 -> 99) succeeds!
    TOPO_CHECK(proc_fork_cfg(0, 50, 0, 0) == -1, 60);
    TOPO_CHECK(proc_fork_cfg(0, PROC_TIER_SVC_MIN, 0, 0) == -1, 61);
    int same_pid = proc_fork_cfg(0, PROC_TIER_USER_MAX, 0, 0);
    TOPO_CHECK(same_pid >= 0, 62);
    if(same_pid == 0){
      TOPO_CHECK(query_self_tier() == PROC_TIER_USER_MAX, 63);
      exit(0);
    }
    int same_st = -1;
    TOPO_CHECK(wait(&same_st) == same_pid && same_st == 0, 64);
    exit(0);
  }
  wait(&st);
  ASSERT_EQ(st, 0, "boot_gate child clean exit");

  // Multi-generation hierarchical sub-DAG:
  // tier 0 spawns a tier-15 sub-coordinator, which itself spawns a tier-25
  // worker via proc_fork_cfg (15 -> 25 downward RPC succeeds, 25 -> 15 upward
  // call/send truncates with EIPC_TOPO, and 15 -> 14 lowering is rejected -1).
  int h_coord_ep = ipc_ep_create();
  ASSERT_EQ(h_coord_ep >= 0, 1, "hier sub-DAG coord_ep");
  int h_coord_cli = ipc_cap_mint(h_coord_ep, CAP_W, 0x0015ULL);
  ASSERT_EQ(h_coord_cli >= 0, 1, "hier sub-DAG coord_cli");
  struct cap_grant_spec h_cspec = { h_coord_ep, CAP_R, 0 };
  int h_coord_r = -1;
  int h_coord_pid = fork_with_caps_tiered(&h_cspec, 1, &h_coord_r, 15);
  if(h_coord_pid == 0){
    TOPO_CHECK(query_self_tier() == 15, 80);
    TOPO_CHECK(proc_fork_cfg(0, 14, 0, 0) == -1, 81);
    TOPO_CHECK(proc_fork_cfg(0, PROC_TIER_SVC_MIN, 0, 0) == -1, 82);

    int h_work_ep = ipc_ep_create();
    TOPO_CHECK(h_work_ep >= 0, 83);
    int h_work_cli = ipc_cap_mint(h_work_ep, CAP_W, 0x1525ULL);
    TOPO_CHECK(h_work_cli >= 0, 84);

    struct pm_cap_spec wspecs[2] = {
      { h_work_ep,   CAP_R, 0,          "sub.work.r" },
      { h_coord_r,   0,     0,          "" }, // unused placeholder replaced below
    };
    // Mint a CAP_W to a second local endpoint owned by tier-15 sub-coordinator
    // so tier-25 worker can attempt upward 25 -> 15 call/send.
    int up15_ep = ipc_ep_create();
    TOPO_CHECK(up15_ep >= 0, 85);
    int up15_r = ipc_cap_mint(up15_ep, CAP_R, 0);
    TOPO_CHECK(up15_r >= 0, 86);
    wspecs[1].src_cap = up15_ep;
    wspecs[1].rights = CAP_W;
    wspecs[1].badge = 0x2515ULL;
    strcpy(wspecs[1].name, "sub.up15.w");

    int wpid = proc_fork_cfg(0, 25, wspecs, 2);
    TOPO_CHECK(wpid >= 0, 87);
    if(wpid == 0){
      ipc_close(h_work_cli);
      TOPO_CHECK(query_self_tier() == 25, 88);
      TOPO_CHECK(proc_fork_cfg(0, 24, 0, 0) == -1, 89);

      int wr = ipc_cap_find("sub.work.r");
      int uw = ipc_cap_find("sub.up15.w");
      TOPO_CHECK(wr >= 0 && uw >= 0, 90);

      struct ipc_msg wmsg;
      struct ipc_request_msg ureq;
      struct ipc_reply_msg wrep, urep;
      TOPO_CHECK(ipc_recv(wr, &wmsg) == EIPC_OK, 91);
      TOPO_CHECK(wmsg.type == IPC_MSG_REQUEST &&
                 wmsg.req.badge == 0x1525ULL && wmsg.req.tag == 0xA15ULL, 92);

      // Upward 25 -> 15 call and send MUST truncate with EIPC_TOPO!
      memset(&ureq, 0, sizeof(ureq));
      memset(&urep, 0, sizeof(urep));
      ureq.tag = 0xBAD;
      TOPO_CHECK(ipc_call(uw, &ureq, &urep) == EIPC_TOPO, 93);
      TOPO_CHECK(ipc_send(uw, &ureq) == EIPC_TOPO, 94);

      memset(&wrep, 0, sizeof(wrep));
      wrep.status = 0;
      wrep.data[0] = wmsg.req.data[0] + 2500ULL;
      TOPO_CHECK(ipc_reply(wmsg.req.rcvid, &wrep) == EIPC_OK, 95);

      ipc_close(wr);
      ipc_close(uw);
      exit(0);
    }
    ipc_close(h_work_ep);
    ipc_close(up15_ep);

    struct ipc_msg cmsg_in;
    struct ipc_request_msg wreq_out;
    struct ipc_reply_msg crep_out, wrep_in;
    TOPO_CHECK(ipc_recv(h_coord_r, &cmsg_in) == EIPC_OK, 96);
    TOPO_CHECK(cmsg_in.type == IPC_MSG_REQUEST &&
               cmsg_in.req.badge == 0x0015ULL && cmsg_in.req.tag == 0xA00ULL, 97);

    // Downward 15 -> 25 RPC succeeds!
    memset(&wreq_out, 0, sizeof(wreq_out));
    memset(&wrep_in, 0, sizeof(wrep_in));
    wreq_out.tag = 0xA15ULL;
    wreq_out.data[0] = cmsg_in.req.data[0] + 150ULL;
    TOPO_CHECK(ipc_call(h_work_cli, &wreq_out, &wrep_in) == EIPC_OK, 98);
    TOPO_CHECK(wrep_in.status == 0, 99);

    ipc_close(h_work_cli);
    ipc_close(up15_r);
    int wst = -1;
    TOPO_CHECK(wait(&wst) == wpid && wst == 0, 100);

    memset(&crep_out, 0, sizeof(crep_out));
    crep_out.status = 0;
    crep_out.data[0] = wrep_in.data[0] + 1ULL;
    TOPO_CHECK(ipc_reply(cmsg_in.req.rcvid, &crep_out) == EIPC_OK, 101);
    ipc_close(h_coord_r);
    exit(0);
  }
  ipc_close(h_coord_ep);

  struct ipc_request_msg hreq;
  struct ipc_reply_msg hrep;
  memset(&hreq, 0, sizeof(hreq));
  memset(&hrep, 0, sizeof(hrep));
  hreq.tag = 0xA00ULL;
  hreq.data[0] = 9ULL;
  ASSERT_EQ(ipc_call(h_coord_cli, &hreq, &hrep), EIPC_OK,
            "hierarchical sub-DAG 0 -> 15 -> 25 RPC");
  ASSERT_EQ(hrep.status, 0, "hierarchical sub-DAG reply status");
  ASSERT_EQ(hrep.data[0], 9ULL + 150ULL + 2500ULL + 1ULL,
            "hierarchical sub-DAG payload");
  ipc_close(h_coord_cli);
  ASSERT_EQ(wait(&st), h_coord_pid, "reap tier-15 sub-coordinator");
  ASSERT_EQ(st, 0, "tier-15 sub-coordinator clean exit");

  int p1 = proc_fork_cfg(0, PROC_TIER_USER_MAX, 0, 0);
  ASSERT_EQ(p1 >= 0, 1, "proc_fork_cfg user ceiling probe");
  if(p1 == 0){
    TOPO_CHECK(query_self_tier() == PROC_TIER_USER_MAX, 64);
    TOPO_CHECK(proc_set_tier(0, PROC_TIER_USER_MAX) == -1, 65);
    TOPO_CHECK(proc_set_tier(getpid(), 50) == -1, 66);

    // At max user tier 99 (< procd 105 < vfsd 110), VFS IPC, fork(), wait(),
    // and disk exec() still work, and forked grandchild inherits locked tier 99!
    struct ipc_request_msg vreq;
    struct ipc_reply_msg vrep;
    memset(&vreq, 0, sizeof(vreq));
    memset(&vrep, 0, sizeof(vrep));
    vreq.tag = VFS_OP_PING;
    TOPO_CHECK(ipc_call(vfs_cap(), &vreq, &vrep) == EIPC_OK && vrep.status == 0, 68);

    int p2 = fork();
    TOPO_CHECK(p2 >= 0, 69);
    if(p2 == 0){
      TOPO_CHECK(query_self_tier() == PROC_TIER_USER_MAX, 70);
      TOPO_CHECK(proc_set_tier(0, PROC_TIER_USER_MAX) == -1, 71);
      TOPO_CHECK(proc_fork_cfg(0, 10, 0, 0) == -1, 72);
      close(1);
      char *eargv[] = { "echo", 0 };
      exec("echo", eargv);
      exit(73);
    }
    int gst = -1;
    TOPO_CHECK(wait(&gst) == p2 && gst == 0, 74);
    exit(0);
  }
  wait(&st);
  ASSERT_EQ(st, 0, "write-once user ceiling & service domain isolation");

  // Verify that once resumed, remote proc_set_tier(child_pid, ...) is strictly
  // rejected even when the child is parked in BLOCKED_REPLY on the parent
  // (preventing inverted wait edges from ever forming at runtime).
  int inv_raw = ipc_ep_create();
  int inv_srv = ipc_cap_mint(inv_raw, CAP_R, 0);
  int inv_cli = ipc_cap_mint(inv_raw, CAP_W, 0);
  ipc_close(inv_raw);
  int inv_child = fork();
  ASSERT_EQ(inv_child >= 0, 1, "fork BLOCKED_REPLY child");
  if(inv_child == 0){
    ipc_close(inv_srv);
    struct ipc_request_msg hreq;
    struct ipc_reply_msg hrep;
    memset(&hreq, 0, sizeof(hreq));
    memset(&hrep, 0, sizeof(hrep));
    hreq.tag = 0x42;
    TOPO_CHECK(ipc_call(inv_cli, &hreq, &hrep) == EIPC_OK && hrep.status == 7, 76);
    TOPO_CHECK(query_self_tier() == PROC_TIER_FREE, 77);
    ipc_close(inv_cli);
    exit(0);
  }
  ipc_close(inv_cli);
  struct ipc_msg imsg;
  struct ipc_reply_msg irep;
  memset(&imsg, 0, sizeof(imsg));
  memset(&irep, 0, sizeof(irep));
  ASSERT_EQ(ipc_recv(inv_srv, &imsg), EIPC_OK, "recv BLOCKED_REPLY handshake");
  ASSERT_EQ(imsg.type, IPC_MSG_REQUEST, "BLOCKED_REPLY handshake type");
  ASSERT_EQ(proc_set_tier(inv_child, 20), -1, "remote set_tier on BLOCKED_REPLY child rejected");
  ASSERT_EQ(ipc_cap_grant(0, inv_child, inv_srv, CAP_R, 0, 0), -1,
            "ipc_cap_grant on BLOCKED_REPLY child rejected");
  irep.status = 7;
  ASSERT_EQ(ipc_reply(imsg.req.rcvid, &irep), EIPC_OK, "reply to BLOCKED_REPLY child");
  ipc_close(inv_srv);
  ASSERT_EQ(wait(&st), inv_child, "reap BLOCKED_REPLY child");
  ASSERT_EQ(st, 0, "BLOCKED_REPLY child clean exit");

  printf("OK\n");
}

static void
test_audit_p1_regressions(void)
{
  printf("[15b] testing fork/grant lock order and reply_recv validation... ");

  // 1. Stress concurrent fork()/fork_frozen() against ipc_cap_grant() with
  //    arbitrary/racing PIDs on a shared endpoint (regression for C-01
  //    p->lock <-> ep->lock AB-BA deadlock).
  int ep = ipc_ep_create();
  ASSERT_EQ(ep >= 0, 1, "C-01 ep create");
  int cli_w = ipc_cap_mint(ep, CAP_W, 0);
  ASSERT_EQ(cli_w >= 0, 1, "C-01 mint CAP_W");

  // C-01: hammer ipc_cap_grant concurrently with proc_fork_cfg for lock-order inversion.
  int spammer = fork();
  ASSERT_EQ(spammer >= 0, 1, "C-01 fork spammer");
  if(spammer == 0){
    ipc_close(cli_w);
    int lep = ipc_ep_create();
    for(int round = 0; round < 16; round++){
      for(int pid = 1; pid < 96; pid++)
        (void)ipc_cap_grant(0, pid, lep, CAP_W, 0, 0);
    }
    ipc_close(lep);
    exit(0);
  }

  int spammer_reaped = 0;
  for(int i = 0; i < 24; i++){
    struct pm_cap_spec wspec = { ep, CAP_W, 0, "" };
    int p = proc_fork_cfg(0, PROC_TIER_FREE, &wspec, 1);
    ASSERT_EQ(p >= 0, 1, "C-01 proc_fork_cfg worker");
    if(p == 0){
      ipc_close(cli_w);
      exit(0);
    }
    // Also spam unprivileged ipc_cap_grant across nearby PIDs while child runs/exits.
    for(int pid = 1; pid < 32; pid++)
      (void)ipc_cap_grant(0, pid, ep, CAP_W, 0, 0);
    for(;;){
      int st = -1;
      int w = wait(&st);
      ASSERT_EQ(st, 0, "C-01 child exit");
      if(w == p)
        break;
      ASSERT_EQ(w, spammer, "C-01 unexpected child pid");
      spammer_reaped = 1;
    }
  }
  if(!spammer_reaped){
    int sst = -1;
    ASSERT_EQ(wait(&sst), spammer, "C-01 reap spammer");
    ASSERT_EQ(sst, 0, "C-01 spammer exit");
  }

  // 2. ipc_reply_recv(..., unext_req == 0) must fail BEFORE delivering reply
  //    so the caller remains BLOCKED_REPLY and receives the real follow-up reply.
  int rr_srv = ipc_cap_mint(ep, CAP_R, 0);
  ASSERT_EQ(rr_srv >= 0, 1, "L-03 mint CAP_R");
  int cpid = fork();
  ASSERT_EQ(cpid >= 0, 1, "L-03 fork caller");
  if(cpid == 0){
    struct ipc_request_msg req;
    struct ipc_reply_msg rep;
    memset(&req, 0, sizeof(req));
    memset(&rep, 0, sizeof(rep));
    req.tag = 0x55;
    int rc = ipc_call(cli_w, &req, &rep);
    if(rc != EIPC_OK || rep.status != 0x1234)
      exit(1);
    exit(0);
  }

  struct ipc_msg rmsg;
  struct ipc_reply_msg bad_rep, good_rep;
  memset(&rmsg, 0, sizeof(rmsg));
  memset(&bad_rep, 0, sizeof(bad_rep));
  memset(&good_rep, 0, sizeof(good_rep));
  ASSERT_EQ(ipc_recv(rr_srv, &rmsg), EIPC_OK, "L-03 recv caller");
  ASSERT_EQ(rmsg.type, IPC_MSG_REQUEST, "L-03 caller type");
  bad_rep.status = 0xbad;
  ASSERT_EQ(ipc_reply_recv(rr_srv, rmsg.req.rcvid, &bad_rep, 0), EIPC_INVAL,
            "L-03 reply_recv NULL unext_req rejected");
  good_rep.status = 0x1234;
  ASSERT_EQ(ipc_reply(rmsg.req.rcvid, &good_rep), EIPC_OK,
            "L-03 caller still waiting after failed reply_recv");
  int cst = -1;
  ASSERT_EQ(wait(&cst), cpid, "L-03 reap caller");
  ASSERT_EQ(cst, 0, "L-03 caller saw good_rep only");

  ipc_close(rr_srv);
  ipc_close(cli_w);
  ipc_close(ep);
  printf("OK\n");
}

// 15. Test per-process capability name table, uniqueness, bounds & fork/execve inheritance
static int
run_exec_cap_probe(void)
{
  if(getenv("PATH") != 0)
    return 10;
  int vcap = ipc_cap_find(CAP_NAME_VFSD);
  int pcap = ipc_cap_find(CAP_NAME_PROCD);
  int tcap = ipc_cap_find(CAP_NAME_TIMERD);
  int scap = ipc_cap_find(CAP_NAME_SRVD);
  if(vcap < 0 || vfs_cap() != vcap ||
     pcap < 0 || procd_cap() != pcap ||
     tcap < 0 || timerd_cap() != tcap ||
     scap < 0 || srvd_cap() != scap)
    return 11;

  // Inherited CAP_R/CAP_GRANT_* from parent must still be absent after fork+execve.
  if(ipc_cap_find("probe.parent.ctl") != EIPC_NOENT ||
     ipc_cap_find("probe.parent.r") != EIPC_NOENT)
    return 12;

  int wslot = ipc_cap_find("probe.exec.w");
  int nslot = ipc_cap_find("probe.exec.n");
  int rslot = ipc_cap_find("probe.exec.r");
  if(wslot < 0 || nslot < 0 || rslot < 0 ||
     wslot == nslot || wslot == rslot || nslot == rslot)
    return 13;

  char nbuf[NCAPNAME];
  memset(nbuf, 0x7f, sizeof(nbuf));
  if(ipc_cap_get_name(rslot, nbuf, sizeof(nbuf)) != 12 ||
     strcmp(nbuf, "probe.exec.r") != 0)
    return 14;

  if(ipc_notify(nslot, 0x5AULL) != EIPC_OK)
    return 15;

  struct ipc_request_msg m;
  memset(&m, 0, sizeof(m));
  m.tag = 0xE7ECULL;
  m.data[0] = (uint64)(((uint32)wslot << 8) | (uint32)nslot);
  if(ipc_send(wslot, &m) != EIPC_OK)
    return 16;

  ipc_close(rslot);
  ipc_close(nslot);
  ipc_close(wslot);
  return 0;
}

static void
test_cap_name_table_and_inheritance(void)
{
  printf("[15/15] testing capability name table & fork/exec inheritance... ");

  // Verify CAP_NAME_VFSD is resolved dynamically (no hardcoded slot 15 needed).
  int vslot = ipc_cap_find(CAP_NAME_VFSD);
  ASSERT_EQ(vslot >= 0 && vslot < NOIPC, 1, "find CAP_NAME_VFSD");
  ASSERT_EQ(vfs_cap(), vslot, "ulib vfs_cap matches ipc_cap_find");

  char nbuf[NCAPNAME + 4];
  memset(nbuf, 'X', sizeof(nbuf));
  ASSERT_EQ(ipc_cap_get_name(vslot, nbuf, NCAPNAME), 4, "get CAP_NAME_VFSD len");
  ASSERT_EQ(strcmp(nbuf, CAP_NAME_VFSD), 0, "get CAP_NAME_VFSD value");

  // Pad lower slots so test capabilities land on non-trivial indices.
  int pad0 = ipc_ep_create();
  int pad1 = ipc_ep_create();
  int ep_a = ipc_ep_create();
  int ep_b = ipc_ep_create();
  ASSERT_EQ(pad0 >= 0 && pad1 >= 0 && ep_a >= 0 && ep_b >= 0, 1, "create eps");
  ASSERT_EQ(ipc_close(pad0), EIPC_OK, "close pad0");

  // Freshly created capability starts unnamed ("").
  memset(nbuf, 'Z', sizeof(nbuf));
  ASSERT_EQ(ipc_cap_get_name(ep_a, nbuf, sizeof(nbuf)), 0, "fresh cap unnamed len");
  ASSERT_EQ(nbuf[0], '\0', "fresh cap unnamed NUL");

  // Invalid indices, NULL (VA 0 readable .text trap!), empty search, bad VA, and length bounds.
  ASSERT_EQ(ipc_cap_find((const char *)0), EIPC_INVAL, "find NULL rejected");
  ASSERT_EQ(ipc_cap_find(""), EIPC_INVAL, "find empty string rejected");
  ASSERT_EQ(ipc_cap_find((const char *)0xffffffffffff0000ULL), EIPC_INVAL, "find bad high VA");
  ASSERT_EQ(ipc_cap_find("no.such.cap"), EIPC_NOENT, "find missing returns EIPC_NOENT");

  ASSERT_EQ(ipc_cap_set_name(-1, "bad"), EIPC_INVAL, "set_name negative slot");
  ASSERT_EQ(ipc_cap_set_name(NOIPC, "bad"), EIPC_INVAL, "set_name OOB slot");
  ASSERT_EQ(ipc_cap_set_name(pad0, "bad"), EIPC_INVAL, "set_name closed slot");
  ASSERT_EQ(ipc_cap_get_name(-1, nbuf, NCAPNAME), EIPC_INVAL, "get_name negative slot");
  ASSERT_EQ(ipc_cap_get_name(pad0, nbuf, NCAPNAME), EIPC_INVAL, "get_name closed slot");
  ASSERT_EQ(ipc_cap_get_name(ep_a, (char *)0, NCAPNAME), EIPC_INVAL, "get_name NULL buf");
  ASSERT_EQ(ipc_cap_get_name(ep_a, nbuf, 0), EIPC_INVAL, "get_name zero len");
  ASSERT_EQ(ipc_cap_get_name(ep_a, (char *)0x4, NCAPNAME), EIPC_INVAL, "get_name .text RO VA");

  // Exact max length (NCAPNAME - 1 chars) succeeds; NCAPNAME chars without NUL fails cleanly.
  char max_name[NCAPNAME];
  char over_name[NCAPNAME + 2];
  for(int i = 0; i < NCAPNAME - 1; i++)
    max_name[i] = 'a' + (i % 26);
  max_name[NCAPNAME - 1] = '\0';
  for(int i = 0; i < NCAPNAME + 1; i++)
    over_name[i] = 'k';
  over_name[NCAPNAME + 1] = '\0';

  ASSERT_EQ(ipc_cap_set_name(ep_a, over_name), EIPC_INVAL, "set_name overlong rejected");
  ASSERT_EQ(ipc_cap_find(over_name), EIPC_INVAL, "find overlong rejected");
  ASSERT_EQ(ipc_cap_set_name(ep_a, max_name), EIPC_OK, "set_name max valid length");
  ASSERT_EQ(ipc_cap_find(max_name), ep_a, "find max valid length");
  ASSERT_EQ(ipc_cap_get_name(ep_a, nbuf, NCAPNAME - 1), EIPC_NOSPACE, "get_name short buf");
  ASSERT_EQ(ipc_cap_get_name(ep_a, nbuf, NCAPNAME), NCAPNAME - 1, "get_name exact buf");
  ASSERT_EQ(strcmp(nbuf, max_name), 0, "get_name max string match");

  // Bad user pointer on set_name must fail without clobbering existing name.
  ASSERT_EQ(ipc_cap_set_name(ep_a, (const char *)0xffffffffffff0000ULL), EIPC_INVAL,
            "set_name bad ptr rejected");
  ASSERT_EQ(ipc_cap_find(max_name), ep_a, "existing name preserved after bad set_name");

  // Uniqueness, idempotent self-set, rename, clear ("" and NULL), and close reuse.
  ASSERT_EQ(ipc_cap_set_name(ep_a, "alpha.cap"), EIPC_OK, "rename ep_a to alpha.cap");
  ASSERT_EQ(ipc_cap_find(max_name), EIPC_NOENT, "old name released after rename");
  ASSERT_EQ(ipc_cap_find("alpha.cap"), ep_a, "find alpha.cap");
  ASSERT_EQ(ipc_cap_set_name(ep_a, "alpha.cap"), EIPC_OK, "idempotent self set_name");
  ASSERT_EQ(ipc_cap_set_name(ep_b, "alpha.cap"), EIPC_BUSY, "duplicate name rejected");
  ASSERT_EQ(ipc_cap_set_name(ep_b, CAP_NAME_VFSD), EIPC_BUSY, "cannot shadow CAP_NAME_VFSD");

  ASSERT_EQ(ipc_cap_set_name(ep_a, ""), EIPC_OK, "clear name via empty string");
  ASSERT_EQ(ipc_cap_find("alpha.cap"), EIPC_NOENT, "cleared name not found");
  ASSERT_EQ(ipc_cap_set_name(ep_b, "alpha.cap"), EIPC_OK, "reuse cleared name on ep_b");
  ASSERT_EQ(ipc_cap_find("alpha.cap"), ep_b, "alpha.cap now points to ep_b");

  ASSERT_EQ(ipc_cap_set_name(ep_b, (const char *)0), EIPC_OK, "clear name via NULL");
  ASSERT_EQ(ipc_cap_get_name(ep_b, nbuf, sizeof(nbuf)), 0, "NULL-cleared len is 0");
  ASSERT_EQ(ipc_cap_set_name(ep_b, "ep.temp"), EIPC_OK, "label ep_b before close");
  ASSERT_EQ(ipc_close(ep_b), EIPC_OK, "close named ep_b");
  ASSERT_EQ(ipc_cap_find("ep.temp"), EIPC_NOENT, "closed slot name gone");
  ASSERT_EQ(ipc_cap_set_name(ep_a, "ep.temp"), EIPC_OK, "reuse closed slot name");

  // Verify ipc_cap_grant with NULL name installs an unnamed slot in FROZEN child
  // (never leaks granter's label), and verify fork_frozen() + execve(..., empty_envp)
  // preserve CAP_W/CAP_N names while stripping parent CAP_R / CAP_GRANT_* names.
  int srv_r = ipc_cap_mint(ep_a, CAP_R, 0);
  int cli_w = ipc_cap_mint(ep_a, CAP_W, 0x77ULL);
  int cli_n = ipc_cap_mint(ep_a, CAP_N, 0);
  ASSERT_EQ(srv_r >= 0 && cli_w >= 0 && cli_n >= 0, 1, "mint r/w/n on ep_a");
  ASSERT_EQ(ipc_cap_set_name(ep_a, "probe.parent.ctl"), EIPC_OK, "name parent ctl");
  ASSERT_EQ(ipc_cap_set_name(srv_r, "probe.parent.r"), EIPC_OK, "name parent r");
  ASSERT_EQ(ipc_cap_set_name(cli_w, "probe.exec.w"), EIPC_OK, "name inheritable w");
  ASSERT_EQ(ipc_cap_set_name(cli_n, "probe.exec.n"), EIPC_OK, "name inheritable n");

  struct pm_cap_spec anon_spec = { ep_a, CAP_W, 0x88ULL, "" };
  int pid = proc_fork_cfg(0, PROC_TIER_FREE, &anon_spec, 1);
  ASSERT_EQ(pid >= 0, 1, "proc_fork_cfg for cap name inheritance");
  if(pid == 0){
    if(ipc_cap_find("probe.parent.ctl") != EIPC_NOENT ||
       ipc_cap_find("probe.parent.r") != EIPC_NOENT)
      exit(1);
    if(ipc_cap_find("probe.exec.w") != cli_w ||
       ipc_cap_find("probe.exec.n") != cli_n)
      exit(2);

    // Unnamed capability granted by parent from named ep_a must arrive with name == ""
    // without leaking "probe.parent.ctl".
    int vcap = vfs_cap();
    int pcap = procd_cap();
    int tcap = timerd_cap();
    int scap = srvd_cap();
    int anon_slot = -1;
    int anon_cnt = 0;
    char gname[NCAPNAME];
    for(int s = 0; s < NOIPC; s++){
      if(s == vcap || s == pcap || s == tcap || s == scap ||
         s == cli_w || s == cli_n)
        continue;
      if(ipc_cap_get_name(s, gname, sizeof(gname)) >= 0){
        anon_slot = s;
        anon_cnt++;
      }
    }
    if(anon_cnt != 1 || anon_slot < 0)
      exit(6);
    if(ipc_cap_get_name(anon_slot, gname, sizeof(gname)) != 0 || gname[0] != '\0')
      exit(7);
    ipc_close(anon_slot);

    // Child can reuse parent's stripped CAP_R name and also create a retained CAP_R across execve.
    int local_ep = ipc_ep_create();
    int local_r = (local_ep >= 0) ? ipc_cap_mint(local_ep, CAP_R, 0) : -1;
    if(local_ep < 0 || local_r < 0)
      exit(3);
    if(ipc_cap_set_name(local_ep, "probe.parent.r") != EIPC_OK)
      exit(4);
    ipc_close(local_ep);
    if(ipc_cap_set_name(local_r, "probe.exec.r") != EIPC_OK)
      exit(5);

    char *pargv[] = { "ipctest", "--exec-cap-probe", 0 };
    char *empty_envp[] = { 0 };
    execve("ipctest", pargv, empty_envp);
    execve("/ipctest", pargv, empty_envp);
    exit(8);
  }

  struct ipc_msg msg;

  // Both CAP_N and badged CAP_W may arrive in either order after execve.
  int got_notify = 0, got_msg = 0;
  for(int k = 0; k < 2; k++){
    memset(&msg, 0, sizeof(msg));
    ASSERT_EQ(ipc_recv(srv_r, &msg), EIPC_OK, "parent recv post-exec event");
    if(msg.type == IPC_MSG_NOTIFY){
      ASSERT_EQ(msg.notify, 0x5AULL, "post-exec CAP_N bits");
      got_notify = 1;
    } else {
      ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "post-exec CAP_W type");
      ASSERT_EQ(msg.req.tag, 0xE7ECULL, "post-exec CAP_W tag");
      ASSERT_EQ(msg.req.badge, 0x77ULL, "post-exec CAP_W badge");
      ASSERT_EQ(msg.req.data[0], (uint64)(((uint32)cli_w << 8) | (uint32)cli_n),
                "post-exec slots preserved");
      got_msg = 1;
    }
  }
  ASSERT_EQ(got_notify && got_msg, 1, "received both post-exec notify and send");

  int st = -1;
  ASSERT_EQ(wait(&st), pid, "wait cap-name child");
  ASSERT_EQ(st, 0, "cap-name fork+execve probe status");

  ASSERT_EQ(ipc_close(cli_n), EIPC_OK, "close cli_n");
  ASSERT_EQ(ipc_close(cli_w), EIPC_OK, "close cli_w");
  ASSERT_EQ(ipc_close(srv_r), EIPC_OK, "close srv_r");
  ASSERT_EQ(ipc_close(ep_a), EIPC_OK, "close ep_a");
  ASSERT_EQ(ipc_close(pad1), EIPC_OK, "close pad1");

  printf("OK\n");
}

static int
run_exec_async_probe(void)
{
  int srv_w = ipc_cap_find("probe.async.w");
  if(srv_w < 0)
    return 10;
  // Post-exec image must have zero stale AsyncCall quota held from pre-exec image:
  // verify we can submit a full NIPC_ASYNC_PER_PROC batch cleanly and reap it.
  int rep_ep = ipc_ep_create();
  if(rep_ep < 0)
    return 11;
  int rep_r = ipc_cap_mint(rep_ep, CAP_R, 0);
  ipc_close(rep_ep);
  if(rep_r < 0)
    return 12;

  struct ipc_request_msg req;
  memset(&req, 0, sizeof(req));
  req.tag = 0x5555ULL;
  for(int i = 0; i < NIPC_ASYNC_PER_PROC; i++){
    req.data[0] = (uint64)i;
    if(ipc_acall(srv_w, rep_r, 0x9000ULL + (uint64)i, &req, 0, 0) != EIPC_OK)
      return 20 + i;
  }
  int got = 0;
  while(got < NIPC_ASYNC_PER_PROC){
    struct ipc_msg ev;
    if(ipc_recv(rep_r, &ev) != EIPC_OK)
      return 40;
    if(ev.type != IPC_MSG_ASYNC || ev.reserved != 0)
      return 43;
    if(ev.async.ipc_ret != EIPC_OK || ev.async.reply.status != 77)
      return 42;
    got++;
    if(ev.async.more > 0){
      struct ipc_async_done done[4];
      int n = ipc_areap(rep_r, done, 4);
      if(n <= 0)
        return 41;
      for(int k = 0; k < n; k++){
        if(done[k].ipc_ret != EIPC_OK || done[k].reply.status != 77)
          return 42;
      }
      got += n;
    }
  }
  ipc_close(rep_r);
  ipc_close(srv_w);
  return 0;
}

static uchar acall_in_buf[NIPC_ASYNC_PER_PROC][256];
static uchar acall_out_buf[NIPC_ASYNC_PER_PROC][256];
static uchar acall_cow_page[4096] __attribute__((aligned(4096)));

static int
acall_recv_reap(int rep_r, struct ipc_async_done *out, int max_n)
{
  struct ipc_msg ev;
  memset(&ev, 0xA5, sizeof(ev));
  ASSERT_EQ(ipc_recv(rep_r, &ev), EIPC_OK, "acall recv IPC_MSG_ASYNC");
  ASSERT_EQ(ev.type, IPC_MSG_ASYNC, "acall event type is IPC_MSG_ASYNC");
  ASSERT_EQ(ev.reserved, 0, "acall event reserved is zero");
  ASSERT_EQ(ev.async.more >= 0, 1, "acall event more >= 0");
  out[0] = ev.async;
  int n = 1;
  if(ev.async.more > 0 && max_n > 1){
    int r = ipc_areap(rep_r, out + 1, max_n - 1);
    ASSERT_EQ(r > 0 && r <= max_n - 1, 1, "acall areap tail count");
    n += r;
  }
  return n;
}

// 16. Test kernel AsyncCall primitive (ipc_acall / ipc_areap):
//   - Concurrent 16x out-of-order replies + bidirectional grants + CAP_R-only reply_ep
//   - Partial ipc_areap() level-triggered re-arm + per-proc quota enforcement
//   - Lazy sbrk + concurrent sbrk(+/-) stress with in-flight grant copies
//   - Concurrent fork() + COW same-page write isolation during in-flight IPC_GRANT_W
//   - Caller exec() & kill() drain of queued/in-service/grant-copying async slots (zero leak)
//   - Server crash 1:1 EIPC_DEAD completion for both queued & in-service slots
//   - Permissions, EIPC_TOPO, self-call, quota EIPC_BUSY, and reply_cap close while inflight
static void
test_async_call_primitive(void)
{
  printf("[16/16] testing AsyncCall (ipc_acall/ipc_areap) & grant safety... ");

  // --- Part A: 16 concurrent calls, out-of-order replies, bidirectional grants,
  //             CAP_R-only reply_ep (no CAP_W/N/GRANT_W), partial reap re-arm,
  //             quota EIPC_BUSY, self-call EIPC_BUSY, bad args ---
  int srv_ep = ipc_ep_create();
  ASSERT_EQ(srv_ep >= 0, 1, "acall srv_ep create");
  int srv_w = ipc_cap_mint(srv_ep, CAP_W, 0xA51CULL);
  ASSERT_EQ(srv_w >= 0, 1, "acall srv_w mint");

  struct cap_grant_spec srv_spec[2] = {
    { srv_ep, CAP_R, 0 },
    { srv_ep, CAP_GRANT_W, 0 },
  };
  int child_slots[2];
  int spid = fork_with_caps(srv_spec, 2, child_slots);
  if(spid == 0){
    int rcap = child_slots[0];
    int gwcap = child_slots[1];
    struct ipc_request_msg reqs[NIPC_ASYNC_PER_PROC];
    uchar tmp[256];

    // Receive all NIPC_ASYNC_PER_PROC requests before replying to any (proves non-blocking!)
    for(int i = 0; i < NIPC_ASYNC_PER_PROC; i++){
      struct ipc_msg rmsg;
      ASSERT_EQ(ipc_recv(rcap, &rmsg), EIPC_OK, "acall srv recv batch");
      ASSERT_EQ(rmsg.type, IPC_MSG_REQUEST, "acall srv batch type");
      reqs[i] = rmsg.req;
      ASSERT_EQ(reqs[i].badge, 0xA51CULL, "acall srv badge");
      ASSERT_EQ(reqs[i].rcvid != 0, 1, "acall srv rcvid non-zero");
      ASSERT_EQ(reqs[i].grant_len[0], 256, "acall grant[0] len");
      ASSERT_EQ(reqs[i].grant_flags[0], IPC_GRANT_R, "acall grant[0] flags");
      ASSERT_EQ(reqs[i].grant_len[1], 256, "acall grant[1] len");
      ASSERT_EQ(reqs[i].grant_flags[1], IPC_GRANT_W, "acall grant[1] flags");
    }

    // Reply in reverse order (out-of-order) after bidirectional grant transform
    for(int i = NIPC_ASYNC_PER_PROC - 1; i >= 0; i--){
      int idx = (int)reqs[i].data[0];
      ASSERT_EQ(ipc_grant_read(reqs[i].rcvid, 0, tmp, 0, 256), EIPC_OK,
                "acall srv grant_read");
      for(int b = 0; b < 256; b++)
        tmp[b] ^= (uchar)(0x5A + idx);
      ASSERT_EQ(ipc_grant_write(reqs[i].rcvid, 1, 0, tmp, 256), EIPC_OK,
                "acall srv grant_write");
      struct ipc_reply_msg rep;
      memset(&rep, 0, sizeof(rep));
      rep.status = 100 + idx;
      rep.data[0] = reqs[i].data[0] * 3 + 7;
      ASSERT_EQ(ipc_reply(reqs[i].rcvid, &rep), EIPC_OK, "acall srv reply");
    }

    // Next phase: hold 1 in-service request while another queues, then exit without replying!
    struct ipc_msg held;
    ASSERT_EQ(ipc_recv(rcap, &held), EIPC_OK, "acall srv recv crash-test #1");
    // Pause briefly so caller finishes queueing the rest before server crashes
    pause(2);
    ipc_close(gwcap);
    ipc_close(rcap);
    exit(0);
  }
  ASSERT_EQ(ipc_close(srv_ep), EIPC_OK, "acall close srv_ep");

  // Create CAP_R-only reply_ep (closing factory immediately so NO CAP_W/N/GRANT_W exists!)
  int rep_ep = ipc_ep_create();
  ASSERT_EQ(rep_ep >= 0, 1, "acall rep_ep create");
  int rep_r = ipc_cap_mint(rep_ep, CAP_R, 0);
  int rep_w = ipc_cap_mint(rep_ep, CAP_W, 0);
  ASSERT_EQ(ipc_close(rep_ep), EIPC_OK, "acall close rep_ep factory");
  ASSERT_EQ(rep_r >= 0 && rep_w >= 0, 1, "acall mint rep_r/rep_w");

  // Permission & validation checks
  struct ipc_request_msg badreq;
  memset(&badreq, 0, sizeof(badreq));
  badreq.tag = 1;
  ASSERT_EQ(ipc_acall(srv_w, rep_w, 1, &badreq, 0, 0), EIPC_PERM,
            "acall non-CAP_R reply_cap rejected");
  ASSERT_EQ(ipc_acall(rep_r, rep_r, 1, &badreq, 0, 0), EIPC_PERM,
            "acall non-CAP_W target_cap rejected");
  ASSERT_EQ(ipc_acall(rep_w, rep_r, 1, &badreq, 0, 0), EIPC_BUSY,
            "acall self-call target==reply rejected");
  ASSERT_EQ(ipc_acall(srv_w, rep_r, 1, 0, 0, 0), EIPC_INVAL,
            "acall NULL req rejected");
  struct ipc_async_done dummy_done;
  ASSERT_EQ(ipc_areap(rep_w, &dummy_done, 1), EIPC_PERM,
            "areap non-CAP_R rejected");
  ASSERT_EQ(ipc_areap(rep_r, 0, 1), EIPC_INVAL, "areap NULL out rejected");
  ASSERT_EQ(ipc_areap(rep_r, &dummy_done, 0), EIPC_INVAL, "areap max_n<=0 rejected");
  ASSERT_EQ(ipc_areap(rep_r, &dummy_done, 1), 0, "areap empty returns 0");

  // Close rep_w so rep_r truly has ZERO CAP_W / CAP_N / CAP_GRANT_W producers!
  ASSERT_EQ(ipc_close(rep_w), EIPC_OK, "acall close rep_w");

  // Submit full NIPC_ASYNC_PER_PROC batch
  for(int i = 0; i < NIPC_ASYNC_PER_PROC; i++){
    for(int b = 0; b < 256; b++){
      acall_in_buf[i][b] = (uchar)((i * 19 + b) & 0xff);
      acall_out_buf[i][b] = 0;
    }
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = 0x100 + (uint64)i;
    req.data[0] = (uint64)i;
    struct ipc_grant gs[2];
    gs[0].va = (uint64)acall_in_buf[i];
    gs[0].len = 256;
    gs[0].flags = IPC_GRANT_R;
    gs[1].va = (uint64)acall_out_buf[i];
    gs[1].len = 256;
    gs[1].flags = IPC_GRANT_W;
    ASSERT_EQ(ipc_acall(srv_w, rep_r, 0x1000ULL + (uint64)i, &req, gs, 2),
              EIPC_OK, "acall submit batch item");
  }

  // Exceeding per-proc quota MUST fail with EIPC_BUSY
  badreq.tag = 0x200;
  ASSERT_EQ(ipc_acall(srv_w, rep_r, 0xDEADULL, &badreq, 0, 0), EIPC_BUSY,
            "acall over NIPC_ASYNC_PER_PROC returns EIPC_BUSY");

  // Reap in small chunks (max_n = 3) to verify IPC_MSG_ASYNC + partial ipc_areap!
  int seen[NIPC_ASYNC_PER_PROC];
  memset(seen, 0, sizeof(seen));
  int reaped_total = 0;
  while(reaped_total < NIPC_ASYNC_PER_PROC){
    struct ipc_async_done done[3];
    int n = acall_recv_reap(rep_r, done, 3);
    for(int k = 0; k < n; k++){
      int idx = (int)(done[k].cookie - 0x1000ULL);
      ASSERT_EQ(idx >= 0 && idx < NIPC_ASYNC_PER_PROC, 1, "acall cookie range");
      ASSERT_EQ(seen[idx], 0, "acall no duplicate completion");
      seen[idx] = 1;
      ASSERT_EQ(done[k].ipc_ret, EIPC_OK, "acall ipc_ret OK");
      ASSERT_EQ(done[k].reply.status, 100 + idx, "acall reply status");
      ASSERT_EQ(done[k].reply.data[0], (uint64)(idx * 3 + 7), "acall reply data");
      for(int b = 0; b < 256; b++){
        uchar exp = (uchar)(((idx * 19 + b) & 0xff) ^ (0x5A + idx));
        ASSERT_EQ(acall_out_buf[idx][b], exp, "acall grant writeback byte");
      }
    }
    reaped_total += n;
  }
  ASSERT_EQ(ipc_areap(rep_r, &dummy_done, 1), 0, "acall compq drained");

  // --- Part B: Server crash 1:1 EIPC_DEAD completion (both in-service & queued!) ---
  const int crash_n = 6;
  for(int i = 0; i < crash_n; i++){
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = 0x300 + (uint64)i;
    ASSERT_EQ(ipc_acall(srv_w, rep_r, 0x2000ULL + (uint64)i, &req, 0, 0),
              EIPC_OK, "acall submit crash-test item");
  }
  int cseen[6];
  memset(cseen, 0, sizeof(cseen));
  int creaped = 0;
  while(creaped < crash_n){
    struct ipc_async_done done[6];
    int n = acall_recv_reap(rep_r, done, 6);
    for(int k = 0; k < n; k++){
      int idx = (int)(done[k].cookie - 0x2000ULL);
      ASSERT_EQ(idx >= 0 && idx < crash_n, 1, "acall crash cookie range");
      ASSERT_EQ(cseen[idx], 0, "acall crash no dup");
      cseen[idx] = 1;
      ASSERT_EQ(done[k].ipc_ret, EIPC_DEAD, "acall crash 1:1 EIPC_DEAD");
    }
    creaped += n;
  }
  int st = -1;
  ASSERT_EQ(wait(&st), spid, "wait acall server");
  ASSERT_EQ(st, 0, "acall server exit 0");
  ASSERT_EQ(ipc_close(srv_w), EIPC_OK, "close dead srv_w");
  ASSERT_EQ(ipc_close(rep_r), EIPC_OK, "close rep_r");

  // --- Part C: Lazy sbrk + concurrent sbrk(+/-) stress + fork()/COW isolation ---
  int mm_ep = ipc_ep_create();
  ASSERT_EQ(mm_ep >= 0, 1, "mm_ep create");
  int mm_w = ipc_cap_mint(mm_ep, CAP_W, 0);
  struct cap_grant_spec mm_spec[1] = { { mm_ep, CAP_R, 0 } };
  int mm_cslot[1];
  int mm_pid = fork_with_caps(mm_spec, 1, mm_cslot);
  if(mm_pid == 0){
    int rcap = mm_cslot[0];
    static uchar ktmp[4096];
    for(;;){
      struct ipc_msg rmsg;
      int rc = ipc_recv(rcap, &rmsg);
      if(rc == EIPC_DEAD)
        break;
      ASSERT_EQ(rc, EIPC_OK, "mm srv recv");
      ASSERT_EQ(rmsg.type, IPC_MSG_REQUEST, "mm srv type");
      const struct ipc_request_msg *req = &rmsg.req;
      struct ipc_reply_msg rep;
      memset(&rep, 0, sizeof(rep));
      if(req->tag == 1){
        // Lazy sbrk cross-page copy stress
        uint32 len = req->grant_len[0];
        if(len > sizeof(ktmp))
          len = sizeof(ktmp);
        memset(ktmp, (int)(0xC0 + (req->data[0] & 0x1f)), len);
        rep.status = ipc_grant_write(req->rcvid, 0, 0, ktmp, len);
      } else if(req->tag == 2){
        // COW test: delay briefly so caller forks & writes same page, then write first half
        pause(2);
        memset(ktmp, 0x7E, 1024);
        rep.status = ipc_grant_write(req->rcvid, 0, 0, ktmp, 1024);
      } else if(req->tag == 3){
        // Busy grant copy loop for kill/exec drain test
        memset(ktmp, 0x42, 4096);
        for(int it = 0; it < 200; it++){
          int grc = ipc_grant_write(req->rcvid, 0, 0, ktmp, 4096);
          if(grc != EIPC_OK)
            break;
        }
        rep.status = 0;
      } else if(req->tag == (1ULL << 63)){
        rep.status = 630;
        rep.data[0] = req->tag ^ req->data[0];
      } else if(req->tag == ((1ULL << 63) | 1ULL)){
        rep.status = 631;
        rep.data[0] = req->tag ^ req->data[0];
      } else if(req->tag == 0x5555ULL){
        rep.status = 77;
      } else if(req->tag == 0x6666ULL){
        // Reply after short pause (for reply_cap close while inflight test)
        pause(2);
        rep.status = 88;
      }
      (void)ipc_reply(req->rcvid, &rep);
    }
    ipc_close(rcap);
    exit(0);
  }
  ASSERT_EQ(ipc_close(mm_ep), EIPC_OK, "close mm_ep");

  int r2_ep = ipc_ep_create();
  int r2_r = ipc_cap_mint(r2_ep, CAP_R, 0);
  int r2_n = ipc_cap_mint(r2_ep, CAP_N, 0);
  ipc_close(r2_ep);
  ASSERT_EQ(r2_r >= 0 && r2_n >= 0, 1, "r2_r/r2_n mint");

  // C0: Full 64-bit req.tag freedom, D = 1 zero-ipc_areap fast path & quota
  //     release, copyout fault non-drop, and D = 20 burst more countdown!
  {
    struct ipc_request_msg hreq;
    struct ipc_reply_msg hrep;
    memset(&hreq, 0, sizeof(hreq));
    memset(&hrep, 0, sizeof(hrep));

    // Verify (1ULL<<63) and ((1ULL<<63)|1) succeed on ipc_call and ipc_call_grant.
    hreq.tag = (1ULL << 63);
    hreq.data[0] = 0x33ULL;
    ASSERT_EQ(ipc_call(mm_w, &hreq, &hrep), EIPC_OK, "ipc_call high-bit tag (1ULL<<63)");
    ASSERT_EQ(hrep.status, 630, "ipc_call (1ULL<<63) status");
    ASSERT_EQ(hrep.data[0], (long)((1ULL << 63) ^ 0x33ULL), "ipc_call (1ULL<<63) echo");

    hreq.tag = (1ULL << 63) | 1ULL;
    hreq.data[0] = 0x44ULL;
    ASSERT_EQ(ipc_call_grant(mm_w, &hreq, &hrep, 0, 0), EIPC_OK,
              "ipc_call_grant high-bit tag ((1ULL<<63)|1)");
    ASSERT_EQ(hrep.status, 631, "ipc_call_grant ((1ULL<<63)|1) status");
    ASSERT_EQ(hrep.data[0], (long)(((1ULL << 63) | 1ULL) ^ 0x44ULL),
              "ipc_call_grant ((1ULL<<63)|1) echo");

    // D = 1 single ipc_acall: ipc_recv delivers IPC_MSG_ASYNC with more == 0
    // and frees the quota slot immediately with ZERO ipc_areap call!
    hreq.tag = (1ULL << 63);
    hreq.data[0] = 0x55ULL;
    ASSERT_EQ(ipc_acall(mm_w, r2_r, 0xD101ULL, &hreq, 0, 0), EIPC_OK,
              "D=1 ipc_acall high-bit tag (1ULL<<63)");
    struct ipc_msg ev;
    memset(&ev, 0xA5, sizeof(ev));
    ASSERT_EQ(ipc_recv(r2_r, &ev), EIPC_OK, "D=1 ipc_recv IPC_MSG_ASYNC");
    ASSERT_EQ(ev.type, IPC_MSG_ASYNC, "D=1 type is IPC_MSG_ASYNC");
    ASSERT_EQ(ev.reserved, 0, "D=1 reserved zero");
    ASSERT_EQ(ev.async.cookie, 0xD101ULL, "D=1 cookie");
    ASSERT_EQ(ev.async.ipc_ret, EIPC_OK, "D=1 ipc_ret");
    ASSERT_EQ(ev.async.more, 0, "D=1 more == 0");
    ASSERT_EQ(ev.async.reply.status, 630, "D=1 reply status");
    ASSERT_EQ(ev.async.reply.data[0], (long)((1ULL << 63) ^ 0x55ULL), "D=1 reply data");

    // Immediately submit full NIPC_ASYNC_PER_PROC (20) burst without calling
    // ipc_areap — proves D = 1 ipc_recv freed the async quota slot!
    for(int i = 0; i < NIPC_ASYNC_PER_PROC; i++){
      memset(&hreq, 0, sizeof(hreq));
      hreq.tag = (1ULL << 63) | 1ULL;
      hreq.data[0] = (uint64)i;
      ASSERT_EQ(ipc_acall(mm_w, r2_r, 0xD200ULL + (uint64)i, &hreq, 0, 0),
                EIPC_OK, "D=20 burst submit after zero-areap D=1");
    }
    // FIFO sync barrier guarantees all 20 completions sit on r2_r->compq.
    memset(&hreq, 0, sizeof(hreq));
    hreq.tag = 0x5555ULL;
    ASSERT_EQ(ipc_call(mm_w, &hreq, &hrep), EIPC_OK, "D=20 burst FIFO barrier");
    ASSERT_EQ(hrep.status, 77, "D=20 burst barrier status");

    // Bad read-only .text VA (0x4) copyout failure must NOT drop queued head item!
    ASSERT_EQ(sys_ipc_recv(r2_r, (struct ipc_msg *)0x4, 0), EIPC_INVAL,
              "bad VA ipc_recv returns EIPC_INVAL without dropping completion");
    ASSERT_EQ(ipc_areap(r2_r, (struct ipc_async_done *)0x4, 1), EIPC_INVAL,
              "bad VA ipc_areap returns EIPC_INVAL without dropping completion");

    // Drain all 20 items in 5 rounds of (1 via ipc_recv + 3 via partial ipc_areap)
    // and assert exact cookie order and live more countdown (19 -> 0)!
    for(int base = 0; base < NIPC_ASYNC_PER_PROC; base += 4){
      memset(&ev, 0xA5, sizeof(ev));
      ASSERT_EQ(ipc_recv(r2_r, &ev), EIPC_OK, "burst ipc_recv head item");
      ASSERT_EQ(ev.type, IPC_MSG_ASYNC, "burst ipc_recv type");
      ASSERT_EQ(ev.async.cookie, 0xD200ULL + (uint64)base, "burst head cookie");
      ASSERT_EQ(ev.async.ipc_ret, EIPC_OK, "burst head ipc_ret");
      ASSERT_EQ(ev.async.more, NIPC_ASYNC_PER_PROC - 1 - base, "burst head more");
      ASSERT_EQ(ev.async.reply.status, 631, "burst head status");
      ASSERT_EQ(ev.async.reply.data[0],
                (long)(((1ULL << 63) | 1ULL) ^ (uint64)base), "burst head data");

      struct ipc_async_done pdone3[3];
      memset(pdone3, 0xA5, sizeof(pdone3));
      ASSERT_EQ(ipc_areap(r2_r, pdone3, 3), 3, "partial ipc_areap(max_n=3)");
      for(int k = 0; k < 3; k++){
        int idx = base + 1 + k;
        ASSERT_EQ(pdone3[k].cookie, 0xD200ULL + (uint64)idx, "partial areap cookie");
        ASSERT_EQ(pdone3[k].ipc_ret, EIPC_OK, "partial areap ipc_ret");
        ASSERT_EQ(pdone3[k].more, NIPC_ASYNC_PER_PROC - 1 - idx,
                  "partial areap more countdown");
        ASSERT_EQ(pdone3[k].reply.status, 631, "partial areap status");
        ASSERT_EQ(pdone3[k].reply.data[0],
                  (long)(((1ULL << 63) | 1ULL) ^ (uint64)idx), "partial areap data");
      }
    }
    ASSERT_EQ(ipc_areap(r2_r, &dummy_done, 1), 0, "compq empty after D=20 burst");
  }

  // C1: Cross-page lazy sbrk buffer + concurrent sbrk(+/-) churn
  char *lazy_base = sbrklazy(3 * 4096);
  ASSERT_EQ(lazy_base != SBRK_ERROR, 1, "sbrklazy 3 pages");
  for(int i = 0; i < 8; i++){
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = 1;
    req.data[0] = (uint64)i;
    struct ipc_grant g;
    g.va = (uint64)(lazy_base + 512); // straddles page 0 -> page 1
    g.len = 4096;
    g.flags = IPC_GRANT_W;
    ASSERT_EQ(ipc_acall(mm_w, r2_r, 0x3000ULL + (uint64)i, &req, &g, 1),
              EIPC_OK, "acall lazy sbrk submit");
  }
  // Concurrently churn heap above lazy_base while server is faulting/writing it
  for(int k = 0; k < 16; k++){
    char *extra = sbrk(4096);
    if(extra != SBRK_ERROR){
      extra[0] = (char)k;
      (void)sbrk(-4096);
    }
  }
  int got_lazy = 0;
  while(got_lazy < 8){
    struct ipc_async_done done[8];
    int n = acall_recv_reap(r2_r, done, 8);
    for(int k = 0; k < n; k++){
      ASSERT_EQ(done[k].ipc_ret, EIPC_OK, "acall lazy ipc_ret");
      ASSERT_EQ(done[k].reply.status, EIPC_OK, "acall lazy copy OK");
    }
    got_lazy += n;
  }
  ASSERT_EQ(sbrk(-(3 * 4096)) != SBRK_ERROR, 1, "release lazy sbrk");

  // C2: In-flight IPC_GRANT_W during fork() + same-page COW write
  memset(acall_cow_page, 0x11, sizeof(acall_cow_page));
  {
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = 2;
    struct ipc_grant g;
    g.va = (uint64)acall_cow_page;
    g.len = 1024;
    g.flags = IPC_GRANT_W;
    ASSERT_EQ(ipc_acall(mm_w, r2_r, 0x4000ULL, &req, &g, 1), EIPC_OK, "acall cow submit");

    int cpid = fork();
    ASSERT_EQ(cpid >= 0, 1, "acall cow fork");
    if(cpid == 0){
      // Child writes second half of the same page and verifies first half stays 0x11 (COW isolated!)
      acall_cow_page[2048] = 0x33;
      pause(4);
      for(int b = 0; b < 1024; b++){
        if(acall_cow_page[b] != 0x11)
          exit(10);
      }
      if(acall_cow_page[2048] != 0x33)
        exit(11);
      exit(0);
    }
    // Parent also writes second half of the same page concurrently while server writes first half!
    acall_cow_page[2048] = 0x22;

    struct ipc_async_done done;
    ASSERT_EQ(acall_recv_reap(r2_r, &done, 1), 1, "acall cow areap");
    ASSERT_EQ(done.ipc_ret, EIPC_OK, "acall cow ipc_ret");
    ASSERT_EQ(done.reply.status, EIPC_OK, "acall cow reply OK");
    for(int b = 0; b < 1024; b++)
      ASSERT_EQ(acall_cow_page[b], 0x7E, "acall cow parent received server writeback");
    ASSERT_EQ(acall_cow_page[2048], 0x22, "acall cow parent adjacent byte preserved");

    int cst = -1;
    ASSERT_EQ(wait(&cst), cpid, "wait cow child");
    ASSERT_EQ(cst, 0, "cow child unaffected by parent async grant write");
  }

  // C3: Caller killed while async grant copy is active + queued slots -> clean drain, no leak
  {
    int kpid = fork();
    ASSERT_EQ(kpid >= 0, 1, "acall kill-drain fork");
    if(kpid == 0){
      int kr_ep = ipc_ep_create();
      int kr = ipc_cap_mint(kr_ep, CAP_R, 0);
      ipc_close(kr_ep);
      struct ipc_request_msg req;
      memset(&req, 0, sizeof(req));
      req.tag = 3;
      struct ipc_grant g;
      g.va = (uint64)acall_cow_page;
      g.len = 4096;
      g.flags = IPC_GRANT_W;
      for(int i = 0; i < 6; i++)
        (void)ipc_acall(mm_w, kr, 0x5000ULL + (uint64)i, &req, &g, 1);
      pause(100);
      exit(0);
    }
    pause(1);
    ASSERT_EQ(kill(kpid), 0, "kill acall drain child");
    int kst = -1;
    ASSERT_EQ(wait(&kst), kpid, "wait killed acall child");
  }

  // C4: Caller calls exec() with in-service & queued async slots -> clean drain & zero quota leak!
  {
    int epid = fork();
    ASSERT_EQ(epid >= 0, 1, "acall exec-drain fork");
    if(epid == 0){
      ASSERT_EQ(ipc_cap_set_name(mm_w, "probe.async.w"), EIPC_OK, "name probe.async.w");
      int er_ep = ipc_ep_create();
      int er = ipc_cap_mint(er_ep, CAP_R, 0);
      ipc_close(er_ep);
      struct ipc_request_msg req;
      memset(&req, 0, sizeof(req));
      req.tag = 3;
      struct ipc_grant g;
      g.va = (uint64)acall_cow_page;
      g.len = 4096;
      g.flags = IPC_GRANT_W;
      for(int i = 0; i < 6; i++)
        ASSERT_EQ(ipc_acall(mm_w, er, 0x6000ULL + (uint64)i, &req, &g, 1), EIPC_OK,
                  "pre-exec acall submit");
      char *pargv[] = { "ipctest", "--exec-async-probe", 0 };
      exec("ipctest", pargv);
      exec("/ipctest", pargv);
      exit(99);
    }
    int est = -1;
    ASSERT_EQ(wait(&est), epid, "wait exec-async child");
    ASSERT_EQ(est, 0, "exec-async child drained cleanly with zero quota leak");
  }

  // C5: Close reply_cap while async calls are in flight -> slots cleanly reclaimed on reply!
  {
    int tmp_ep = ipc_ep_create();
    int tmp_r = ipc_cap_mint(tmp_ep, CAP_R, 0);
    ipc_close(tmp_ep);
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = 0x6666ULL;
    for(int i = 0; i < 4; i++)
      ASSERT_EQ(ipc_acall(mm_w, tmp_r, 0x7000ULL + (uint64)i, &req, 0, 0),
                EIPC_OK, "acall before reply_cap close");
    ASSERT_EQ(ipc_close(tmp_r), EIPC_OK, "close reply_cap while inflight");
    // Closing reply_cap must immediately cancel & reclaim all bound AsyncCall slots
    // so full NIPC_ASYNC_PER_PROC quota is available right away without waiting!
    req.tag = 0x5555ULL;
    for(int i = 0; i < NIPC_ASYNC_PER_PROC; i++)
      ASSERT_EQ(ipc_acall(mm_w, r2_r, 0x8000ULL + (uint64)i, &req, 0, 0),
                EIPC_OK, "full quota after reply_cap close");
    int got = 0;
    while(got < NIPC_ASYNC_PER_PROC){
      struct ipc_async_done done[8];
      got += acall_recv_reap(r2_r, done, 8);
    }
  }

  // C6: Deterministic Priority 1 (IPC_MSG_ASYNC) vs Priority 2 bit-63
  //     IPC_MSG_NOTIFY coexistence on the same endpoint!
  {
    struct ipc_request_msg req;
    struct ipc_reply_msg srep;
    memset(&req, 0, sizeof(req));
    req.tag = 0x5555ULL;
    ASSERT_EQ(ipc_acall(mm_w, r2_r, 0x9100ULL, &req, 0, 0), EIPC_OK,
              "acall prio item 0");
    ASSERT_EQ(ipc_acall(mm_w, r2_r, 0x9101ULL, &req, 0, 0), EIPC_OK,
              "acall prio item 1");
    // FIFO sync barrier on mm_w guarantees both acall items are completed on r2_r's compq!
    ASSERT_EQ(ipc_call(mm_w, &req, &srep), EIPC_OK, "sync barrier on mm_w");
    ASSERT_EQ(srep.status, 77, "sync barrier status");

    // Arm bit 63 on notify_pending while compq_cnt == 2 on the same endpoint!
    ASSERT_EQ(ipc_notify(r2_n, (1ULL << 63)), EIPC_OK,
              "ipc_notify bit 63 on async reply_ep");

    // 1st recv MUST deliver Priority 1 IPC_MSG_ASYNC #1 (more == 1)!
    struct ipc_msg aev;
    memset(&aev, 0, sizeof(aev));
    ASSERT_EQ(ipc_recv(r2_r, &aev), EIPC_OK, "prio recv async #1");
    ASSERT_EQ(aev.type, IPC_MSG_ASYNC, "prio #1 type is IPC_MSG_ASYNC");
    ASSERT_EQ(aev.async.cookie, 0x9100ULL, "prio #1 cookie");
    ASSERT_EQ(aev.async.ipc_ret, EIPC_OK, "prio #1 ret");
    ASSERT_EQ(aev.async.more, 1, "prio #1 more == 1");

    // 2nd recv MUST AGAIN deliver Priority 1 IPC_MSG_ASYNC #2 (more == 0) before bit-63 notify!
    memset(&aev, 0, sizeof(aev));
    ASSERT_EQ(ipc_recv(r2_r, &aev), EIPC_OK, "prio recv async #2");
    ASSERT_EQ(aev.type, IPC_MSG_ASYNC, "prio #2 type is IPC_MSG_ASYNC");
    ASSERT_EQ(aev.async.cookie, 0x9101ULL, "prio #2 cookie");
    ASSERT_EQ(aev.async.ipc_ret, EIPC_OK, "prio #2 ret");
    ASSERT_EQ(aev.async.more, 0, "prio #2 more == 0");

    // 3rd recv MUST deliver intact bit-63 Priority 2 IPC_MSG_NOTIFY!
    struct ipc_msg nev;
    memset(&nev, 0, sizeof(nev));
    ASSERT_EQ(ipc_recv(r2_r, &nev), EIPC_OK, "recv bit-63 IPC_MSG_NOTIFY");
    ASSERT_EQ(nev.type, IPC_MSG_NOTIFY, "bit-63 notify type is IPC_MSG_NOTIFY");
    ASSERT_EQ(nev.notify, (long)(1ULL << 63), "bit-63 notify payload preserved");
    ASSERT_EQ(ipc_areap(r2_r, &dummy_done, 1), 0, "compq empty after bit-63 notify");
  }

  ASSERT_EQ(ipc_close(r2_n), EIPC_OK, "close r2_n");
  ASSERT_EQ(ipc_close(r2_r), EIPC_OK, "close r2_r");
  ASSERT_EQ(ipc_close(mm_w), EIPC_OK, "close mm_w");
  int mst = -1;
  ASSERT_EQ(wait(&mst), mm_pid, "wait mm srv");
  ASSERT_EQ(mst, 0, "mm srv exit 0");

  // --- Part D: Topology tier EIPC_TOPO enforcement on ipc_acall ---
  int t_ep = ipc_ep_create();
  int t_w = ipc_cap_mint(t_ep, CAP_W, 0);
  struct cap_grant_spec t_spec[1] = { { t_ep, CAP_R, 0 } };
  int t_cslot[1];
  int t_srv = fork_with_caps_tiered(t_spec, 1, t_cslot, 20);
  if(t_srv == 0){
    struct ipc_msg rmsg;
    while(ipc_recv(t_cslot[0], &rmsg) == EIPC_OK){
      if(rmsg.type != IPC_MSG_REQUEST)
        continue;
      struct ipc_reply_msg rep;
      memset(&rep, 0, sizeof(rep));
      rep.status = 0;
      (void)ipc_reply(rmsg.req.rcvid, &rep);
    }
    ipc_close(t_cslot[0]);
    exit(0);
  }
  ipc_close(t_ep);

  int t_cli = proc_fork_cfg(0, 20, 0, 0); // same tier as target (20 >= 20 -> EIPC_TOPO!)
  ASSERT_EQ(t_cli >= 0, 1, "acall topo child proc_fork_cfg");
  if(t_cli == 0){
    if(query_self_tier() != 20)
      exit(1);
    int cr_ep = ipc_ep_create();
    int cr = ipc_cap_mint(cr_ep, CAP_R, 0);
    ipc_close(cr_ep);
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = 1;
    if(ipc_acall(t_w, cr, 1, &req, 0, 0) != EIPC_TOPO)
      exit(2);
    ipc_close(cr);
    ipc_close(t_w);
    exit(0);
  }
  int tst = -1;
  ASSERT_EQ(wait(&tst), t_cli, "wait topo acall child");
  ASSERT_EQ(tst, 0, "same-tier ipc_acall rejected with EIPC_TOPO");

  ipc_close(t_w);
  ASSERT_EQ(wait(&tst), t_srv, "wait topo acall srv");
  ASSERT_EQ(tst, 0, "topo acall srv exit 0");

  printf("OK\n");
}

#define DYN_NWORKERS          12
#define DYN_EXTRA_EPS          9
#define DYN_ACALLS_PER_WORKER NIPC_ASYNC_PER_PROC
#define DYN_TOTAL_ACALLS      (DYN_NWORKERS * DYN_ACALLS_PER_WORKER)

static uint64 dyn_srv_rcvids[DYN_TOTAL_ACALLS];
static uint64 dyn_srv_gids[DYN_TOTAL_ACALLS];
static uchar  dyn_w_in[DYN_ACALLS_PER_WORKER][32];
static uchar  dyn_w_out[DYN_ACALLS_PER_WORKER][32];

// Measure exact system-wide free 4 KiB pages in a short-lived child (so child
// exit + freewalk reclaims all intermediate page-table pages). When check_oom
// is non-zero, also verifies OOM EIPC_NOSPACE reserve protection and zero-page
// sync IPC progress while free RAM is exhausted.
static int
measure_free_pages_and_oom(int check_oom)
{
  int pid = fork();
  ASSERT_EQ(pid >= 0, 1, "measure_free_pages fork");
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

    if(check_oom){
      // At zero free physical pages, sync IPC hot path must remain allocation-free.
      struct ipc_request_msg preq;
      struct ipc_reply_msg prep;
      memset(&preq, 0, sizeof(preq));
      memset(&prep, 0, sizeof(prep));
      preq.tag = VFS_OP_PING;
      if(ipc_call(vfs_cap(), &preq, &prep) != EIPC_OK || prep.status != 0)
        exit(-101);

      // Unprivileged caller cannot dip into NIPC_EP_SVC_RSV static OOM reserve
      // once remaining non-reserve static chunk-0 slots fill and kalloc() == 0.
      int held[NOIPC];
      int nheld = 0;
      int saw_oom_nospace = 0;
      for(int i = 0; i < NOIPC - 4; i++){
        int c = ipc_ep_create();
        if(c == EIPC_NOSPACE){
          saw_oom_nospace = 1;
          break;
        }
        if(c < 0)
          exit(-102);
        held[nheld++] = c;
      }
      for(int i = 0; i < nheld; i++){
        if(ipc_close(held[i]) != EIPC_OK)
          exit(-103);
      }
      if(!saw_oom_nospace)
        exit(-104);
    }

    if(sbrk(-((int)((uint64)sbrk(0) - sz0))) == SBRK_ERROR)
      exit(-105);

    if(check_oom){
      // Once RAM is restored, dynamic chunk allocation immediately scales past chunk 0.
      int held[NOIPC];
      int nheld = 0;
      for(int i = 0; i < NOIPC - 4; i++){
        int c = ipc_ep_create();
        if(c < 0)
          exit(-106);
        held[nheld++] = c;
      }
      for(int i = 0; i < nheld; i++){
        if(ipc_close(held[i]) != EIPC_OK)
          exit(-107);
      }
    }

    exit(n);
  }

  int st = -1;
  ASSERT_EQ(wait(&st), pid, "measure_free_pages wait");
  ASSERT_EQ(st > 0, 1, "measure_free_pages status > 0");
  return st;
}

// 17. Stress dynamic 4 KiB page-chunked endpoints (>80 live) & AsyncCall pool
//     (>160 concurrent in-flight ipc_acall slots, 11-bit rcvid indices >127,
//     freed-dynamic-chunk stale rcvid UAF defense, OOM reserve protection, and
//     exact physical page reclamation free1 == free0).
static void
test_dynamic_ep_and_async_pools(void)
{
  printf("[17/17] testing dynamic page-chunked endpoint & AsyncCall pools... ");

  // Warm up COW/OOM check, then snapshot baseline free physical page count.
  (void)measure_free_pages_and_oom(1);
  int free0 = measure_free_pages_and_oom(0);

  int srv_ep = ipc_ep_create();
  int bar_ep = ipc_ep_create();
  int ctl_ep = ipc_ep_create();
  ASSERT_EQ(srv_ep >= 0 && bar_ep >= 0 && ctl_ep >= 0, 1, "dyn coord eps");

  int bar_r = ipc_cap_mint(bar_ep, CAP_R, 0);
  int bar_w = ipc_cap_mint(bar_ep, CAP_W, 0);
  ASSERT_EQ(ipc_close(bar_ep), EIPC_OK, "close bar_ep factory");

  int ctl_r = ipc_cap_mint(ctl_ep, CAP_R, 0);
  int srv_w = ipc_cap_mint(srv_ep, CAP_W, 0xD19CULL);
  ASSERT_EQ(bar_r >= 0 && bar_w >= 0 && ctl_r >= 0 && srv_w >= 0, 1,
            "dyn coord caps");

  struct cap_grant_spec srv_specs[2] = {
    { srv_ep, CAP_R, 0 },
    { ctl_ep, CAP_W, 0 },
  };
  int srv_slots[2];
  int srv_pid = fork_with_caps(srv_specs, 2, srv_slots);
  if(srv_pid == 0){
    int s_rcap = srv_slots[0];
    int c_wcap = srv_slots[1];
    uint64 max_aidx = 0;
    uint64 stale_high_rcvid = 0;
    uint64 sum_payload = 0;

    // Hold all 192 AsyncCall slots in ASYNC_IN_SERVICE simultaneously!
    for(int i = 0; i < DYN_TOTAL_ACALLS; i++){
      struct ipc_msg rmsg;
      ASSERT_EQ(ipc_recv(s_rcap, &rmsg), EIPC_OK, "dyn srv recv 192");
      ASSERT_EQ(rmsg.type, IPC_MSG_REQUEST, "dyn srv recv type");
      ASSERT_EQ(rmsg.req.badge, 0xD19CULL, "dyn srv badge");
      ASSERT_EQ(rmsg.req.rcvid != 0, 1, "dyn srv rcvid");
      ASSERT_EQ(rmsg.req.grant_len[0], 32, "dyn srv grant0 len");
      ASSERT_EQ(rmsg.req.grant_len[1], 32, "dyn srv grant1 len");
      dyn_srv_rcvids[i] = rmsg.req.rcvid;
      dyn_srv_gids[i] = rmsg.req.data[0];

      uint64 aidx = (rmsg.req.rcvid >> 1) & 0x7ffULL;
      if(aidx > max_aidx)
        max_aidx = aidx;
      if(aidx >= 128 && stale_high_rcvid == 0)
        stale_high_rcvid = rmsg.req.rcvid;
    }
    ASSERT_EQ(max_aidx >= 128, 1, "11-bit rcvid index exceeded old 7-bit 128 limit");
    ASSERT_EQ(stale_high_rcvid != 0, 1, "captured dynamic-chunk rcvid >= 128");

    // While at peak load (~192 slots in chunks 0..14), probe:
    //  (a) valid in-range index 800 (< NIPC_ASYNC_MAX) in an unallocated dynamic chunk -> EIPC_DEAD
    //  (b) out-of-bounds 11-bit index 1800 (>= NIPC_ASYNC_TOTAL_SLOTS) -> EIPC_INVAL
    uchar tmp[32];
    struct ipc_reply_msg bad_rep;
    memset(&bad_rep, 0, sizeof(bad_rep));
    uint64 unalloc_rcvid = (1ULL << 12) | (800ULL << 1) | 1ULL;
    uint64 oob_rcvid = (1ULL << 12) | (1800ULL << 1) | 1ULL;
    ASSERT_EQ(ipc_reply(unalloc_rcvid, &bad_rep), EIPC_DEAD,
              "reply to unallocated dynamic async chunk returns EIPC_DEAD");
    ASSERT_EQ(ipc_grant_read(unalloc_rcvid, 0, tmp, 0, 16), EIPC_DEAD,
              "grant_read on unallocated dynamic async chunk returns EIPC_DEAD");
    ASSERT_EQ(ipc_reply(oob_rcvid, &bad_rep), EIPC_INVAL,
              "reply to out-of-bounds 11-bit async index returns EIPC_INVAL");

    // Synchronize with parent at peak simultaneous endpoint + async slot occupancy.
    struct ipc_request_msg creq;
    struct ipc_reply_msg crep;
    memset(&creq, 0, sizeof(creq));
    creq.tag = 1;
    creq.data[0] = max_aidx;
    ASSERT_EQ(ipc_call(c_wcap, &creq, &crep), EIPC_OK, "dyn srv peak barrier");

    // Reply out-of-order (reverse) to all 192 requests with transformed grant data.
    for(int i = DYN_TOTAL_ACALLS - 1; i >= 0; i--){
      uint64 gid = dyn_srv_gids[i];
      ASSERT_EQ(ipc_grant_read(dyn_srv_rcvids[i], 0, tmp, 0, 32), EIPC_OK,
                "dyn srv grant_read");
      for(int b = 0; b < 32; b++)
        tmp[b] ^= (uchar)(0xA3U ^ (uint)(gid & 0x7fULL));
      ASSERT_EQ(ipc_grant_write(dyn_srv_rcvids[i], 1, 0, tmp, 32), EIPC_OK,
                "dyn srv grant_write");

      struct ipc_reply_msg rep;
      memset(&rep, 0, sizeof(rep));
      rep.status = (int)(1000 + gid);
      rep.data[0] = gid * 17ULL + 41ULL;
      sum_payload += rep.data[0];
      ASSERT_EQ(ipc_reply(dyn_srv_rcvids[i], &rep), EIPC_OK, "dyn srv reply");
    }

    // Wait until parent confirms all 12 workers reaped completions & exited
    // (guaranteeing the dynamic async chunk pages have been kfree()d!).
    memset(&creq, 0, sizeof(creq));
    creq.tag = 2;
    creq.data[0] = sum_payload;
    ASSERT_EQ(ipc_call(c_wcap, &creq, &crep), EIPC_OK, "dyn srv post-reclaim barrier");

    // Stale rcvid pointing into a now-kfree()d dynamic async chunk must fail
    // cleanly with EIPC_DEAD without touching freed memory.
    ASSERT_EQ(ipc_reply(stale_high_rcvid, &bad_rep), EIPC_DEAD,
              "stale rcvid on kfree'd dynamic async chunk returns EIPC_DEAD");
    ASSERT_EQ(ipc_grant_read(stale_high_rcvid, 0, tmp, 0, 16), EIPC_DEAD,
              "stale grant_read on kfree'd dynamic async chunk returns EIPC_DEAD");

    ipc_close(c_wcap);
    ipc_close(s_rcap);
    exit(0);
  }
  ASSERT_EQ(ipc_close(srv_ep), EIPC_OK, "close srv_ep factory");
  ASSERT_EQ(ipc_close(ctl_ep), EIPC_OK, "close ctl_ep factory");

  int wpids[DYN_NWORKERS];
  for(int w = 0; w < DYN_NWORKERS; w++){
    int pid = fork();
    ASSERT_EQ(pid >= 0, 1, "dyn worker fork");
    if(pid == 0){
      // Inherited vfsd, procd, timerd, srvd, bar_w, srv_w (6 slots); 10 slots free!
      int rep_raw = ipc_ep_create();
      if(rep_raw < 0)
        exit(10);
      int rep_r = ipc_cap_mint(rep_raw, CAP_R, 0);
      ipc_close(rep_raw);
      if(rep_r < 0)
        exit(11);

      int extra_eps[DYN_EXTRA_EPS];
      for(int e = 0; e < DYN_EXTRA_EPS; e++){
        extra_eps[e] = ipc_ep_create();
        if(extra_eps[e] < 0)
          exit(20 + e);
      }

      for(int i = 0; i < DYN_ACALLS_PER_WORKER; i++){
        uint64 gid = (uint64)(w * DYN_ACALLS_PER_WORKER + i);
        for(int b = 0; b < 32; b++){
          dyn_w_in[i][b] = (uchar)((gid * 13ULL + (uint64)b * 7ULL + 5ULL) & 0xffULL);
          dyn_w_out[i][b] = 0;
        }
        struct ipc_request_msg req;
        memset(&req, 0, sizeof(req));
        req.tag = 0xD000ULL + gid;
        req.data[0] = gid;
        struct ipc_grant gs[2] = {
          { (uint64)dyn_w_in[i],  32, IPC_GRANT_R },
          { (uint64)dyn_w_out[i], 32, IPC_GRANT_W },
        };
        if(ipc_acall(srv_w, rep_r, 0xC000ULL + gid, &req, gs, 2) != EIPC_OK)
          exit(40 + i);
      }

      // Per-proc quota (16) must still reject a 17th acall with EIPC_BUSY.
      struct ipc_request_msg over_req;
      memset(&over_req, 0, sizeof(over_req));
      over_req.tag = 0xDEADULL;
      if(ipc_acall(srv_w, rep_r, 0xFFFFULL, &over_req, 0, 0) != EIPC_BUSY)
        exit(60);

      // Park at parent barrier while holding all 10 endpoints & 16 acalls live!
      struct ipc_request_msg breq;
      struct ipc_reply_msg brep;
      memset(&breq, 0, sizeof(breq));
      breq.tag = 0xB0;
      breq.data[0] = (uint64)w;
      if(ipc_call(bar_w, &breq, &brep) != EIPC_OK || brep.status != 0)
        exit(61);

      // Reap and verify all 16 completions.
      int seen[DYN_ACALLS_PER_WORKER];
      memset(seen, 0, sizeof(seen));
      int got = 0;
      while(got < DYN_ACALLS_PER_WORKER){
        struct ipc_async_done done[8];
        int n = acall_recv_reap(rep_r, done, 8);
        for(int k = 0; k < n; k++){
          uint64 gid = done[k].cookie - 0xC000ULL;
          int idx = (int)(gid - (uint64)(w * DYN_ACALLS_PER_WORKER));
          if(idx < 0 || idx >= DYN_ACALLS_PER_WORKER || seen[idx])
            exit(70);
          seen[idx] = 1;
          if(done[k].ipc_ret != EIPC_OK ||
             done[k].reply.status != (int)(1000 + gid) ||
             done[k].reply.data[0] != gid * 17ULL + 41ULL)
            exit(71);
          for(int b = 0; b < 32; b++){
            uchar exp = (uchar)(((gid * 13ULL + (uint64)b * 7ULL + 5ULL) & 0xffULL) ^
                                (0xA3U ^ (uint)(gid & 0x7fULL)));
            if(dyn_w_out[idx][b] != exp)
              exit(72);
          }
        }
        got += n;
      }

      ipc_close(rep_r);
      ipc_close(srv_w);
      ipc_close(bar_w);

      // Verify all 9 extra dynamically allocated endpoints are live & functional, then close.
      for(int e = 0; e < DYN_EXTRA_EPS; e++){
        int r = ipc_cap_mint(extra_eps[e], CAP_R, 0);
        if(r < 0)
          exit(80 + e);
        if(ipc_close(r) != EIPC_OK || ipc_close(extra_eps[e]) != EIPC_OK)
          exit(90 + e);
      }

      exit(0);
    }
    wpids[w] = pid;
  }
  ASSERT_EQ(ipc_close(bar_w), EIPC_OK, "parent close bar_w");
  ASSERT_EQ(ipc_close(srv_w), EIPC_OK, "parent close srv_w");

  // Wait for all 12 workers AND server to reach the peak-occupancy barrier:
  // at this instant >= 123 test endpoints (>80) and 192 AsyncCall slots (>160) are live!
  uint64 bar_rcvids[DYN_NWORKERS];
  for(int w = 0; w < DYN_NWORKERS; w++){
    struct ipc_msg bm;
    ASSERT_EQ(ipc_recv(bar_r, &bm), EIPC_OK, "parent recv worker peak barrier");
    ASSERT_EQ(bm.type, IPC_MSG_REQUEST, "worker barrier type");
    ASSERT_EQ(bm.req.tag, 0xB0, "worker barrier tag");
    bar_rcvids[w] = bm.req.rcvid;
  }
  struct ipc_msg cm;
  ASSERT_EQ(ipc_recv(ctl_r, &cm), EIPC_OK, "parent recv srv peak barrier");
  ASSERT_EQ(cm.type, IPC_MSG_REQUEST, "srv peak barrier type");
  ASSERT_EQ(cm.req.tag, 1, "srv peak barrier tag");
  ASSERT_EQ(cm.req.data[0] >= 128, 1, "parent observed max_aidx >= 128");

  // Create & exercise one more endpoint right at peak occupancy (124th test ep).
  int peak_ep = ipc_ep_create();
  ASSERT_EQ(peak_ep >= 0, 1, "create 124th test ep at peak load");
  int peak_r = ipc_cap_mint(peak_ep, CAP_R, 0);
  int peak_w = ipc_cap_mint(peak_ep, CAP_W, 0);
  ASSERT_EQ(peak_r >= 0 && peak_w >= 0, 1, "mint on 124th test ep");
  struct ipc_request_msg sreq;
  memset(&sreq, 0, sizeof(sreq));
  ASSERT_EQ(ipc_send(peak_w, &sreq), EIPC_BUSY, "self-send on 124th test ep");
  ASSERT_EQ(ipc_close(peak_w), EIPC_OK, "close peak_w");
  ASSERT_EQ(ipc_close(peak_r), EIPC_OK, "close peak_r");
  ASSERT_EQ(ipc_close(peak_ep), EIPC_OK, "close peak_ep");

  // Release server and all 12 workers from the peak barrier.
  struct ipc_reply_msg ok_rep;
  memset(&ok_rep, 0, sizeof(ok_rep));
  ASSERT_EQ(ipc_reply(cm.req.rcvid, &ok_rep), EIPC_OK, "release srv peak barrier");
  for(int w = 0; w < DYN_NWORKERS; w++)
    ASSERT_EQ(ipc_reply(bar_rcvids[w], &ok_rep), EIPC_OK, "release worker barrier");

  // Receive server's post-reply barrier (carrying runtime sum across all 192 calls),
  // wait for all 12 workers to exit (reclaiming all dynamic ep/async chunk pages),
  // then release server to test stale-rcvid safety on kfree'd dynamic chunk memory.
  ASSERT_EQ(ipc_recv(ctl_r, &cm), EIPC_OK, "parent recv srv post-reply barrier");
  ASSERT_EQ(cm.type, IPC_MSG_REQUEST, "srv post-reply type");
  ASSERT_EQ(cm.req.tag, 2, "srv post-reply tag");
  uint64 srv_sum = cm.req.data[0];
  uint64 exp_sum = (uint64)DYN_TOTAL_ACALLS * 41ULL +
                   17ULL * (uint64)(DYN_TOTAL_ACALLS - 1) * (uint64)DYN_TOTAL_ACALLS / 2ULL;
  ASSERT_EQ(srv_sum, exp_sum, "192 concurrent ipc_acall payload sum");

  for(int w = 0; w < DYN_NWORKERS; w++){
    int wst = -1;
    int reaped_pid = wait(&wst);
    ASSERT_EQ(reaped_pid > 0, 1, "reap dyn worker pid");
    ASSERT_EQ(wst, 0, "dyn worker clean exit");
    (void)wpids;
  }
  ASSERT_EQ(ipc_close(bar_r), EIPC_OK, "close bar_r");

  ASSERT_EQ(ipc_reply(cm.req.rcvid, &ok_rep), EIPC_OK, "release srv post-reclaim check");
  int sst = -1;
  ASSERT_EQ(wait(&sst), srv_pid, "reap dyn srv");
  ASSERT_EQ(sst, 0, "dyn srv clean exit");
  ASSERT_EQ(ipc_close(ctl_r), EIPC_OK, "close ctl_r");

  // Verify 100% of dynamically allocated 4 KiB ep_chunks and async_chunks pages
  // were kfree()d back to the physical page allocator!
  int free1 = measure_free_pages_and_oom(0);
  ASSERT_EQ(free1, free0, "zero physical pages leaked after dynamic pool storm");

  int total_test_eps = DYN_NWORKERS * (1 + DYN_EXTRA_EPS) + 4;
  printf("OK (eps=%d acalls=%d sum=%lu)\n",
         total_test_eps, DYN_TOTAL_ACALLS, srv_sum);
}

// 18. Test IPC_RECV_EVENTS_ONLY receive filter:
//   - Invalid flag bits rejected with EIPC_INVAL (preserving L-03 reply_recv atomicity)
//   - Both pre-queued & newly arriving ipc_send / ipc_call / ipc_acall requests stay
//     queued in ep->sendq without waking an EVENTS_ONLY waiter
//   - IPC_MSG_NOTIFY and IPC_MSG_ASYNC immediately wake an EVENTS_ONLY waiter
//   - Subsequent normal ipc_recv drains all queued sendq requests in exact FIFO order
//   - EIPC_DEAD returned / woken when zero event producers remain even while CAP_W exists
static void
test_ipc_recv_events_only(void)
{
  printf("[18/18] testing IPC_RECV_EVENTS_ONLY filter & sendq preservation... ");

  int ep_raw = ipc_ep_create();
  ASSERT_EQ(ep_raw >= 0, 1, "events_only ep create");
  int rcap = ipc_cap_mint(ep_raw, CAP_R, 0);
  int wcap = ipc_cap_mint(ep_raw, CAP_W, 0xE701ULL);
  int ncap = ipc_cap_mint(ep_raw, CAP_N, 0);
  ASSERT_EQ(rcap >= 0 && wcap >= 0 && ncap >= 0, 1, "events_only mint r/w/n");
  ASSERT_EQ(ipc_close(ep_raw), EIPC_OK, "events_only close factory");

  // Part A: Invalid flags rejected with EIPC_INVAL (and never spend reply_recv rcvid).
  struct ipc_msg msg;
  memset(&msg, 0, sizeof(msg));
  ASSERT_EQ(ipc_recv_flags(rcap, &msg, 0x2U), EIPC_INVAL, "recv bad flag 0x2 rejected");
  ASSERT_EQ(ipc_recv_flags(rcap, &msg, ~0U), EIPC_INVAL, "recv bad flag ~0U rejected");

  int c0 = fork();
  ASSERT_EQ(c0 >= 0, 1, "events_only bad-flag caller fork");
  if(c0 == 0){
    ipc_close(ncap);
    struct ipc_request_msg req;
    struct ipc_reply_msg rep;
    memset(&req, 0, sizeof(req));
    memset(&rep, 0, sizeof(rep));
    req.tag = 0x51;
    if(ipc_call(wcap, &req, &rep) != EIPC_OK || rep.status != 0x4321)
      exit(1);
    ipc_close(wcap);
    exit(0);
  }
  ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_OK, "recv c0 call");
  ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "c0 call type");
  ASSERT_EQ(msg.req.tag, 0x51, "c0 call tag");
  struct ipc_reply_msg bad_rep, good_rep;
  memset(&bad_rep, 0, sizeof(bad_rep));
  memset(&good_rep, 0, sizeof(good_rep));
  bad_rep.status = 0xBAD;
  ASSERT_EQ(ipc_reply_recv_flags(rcap, msg.req.rcvid, &bad_rep, &msg, 0x4U), EIPC_INVAL,
            "reply_recv bad flag fails before spending rcvid");
  good_rep.status = 0x4321;
  ASSERT_EQ(ipc_reply(msg.req.rcvid, &good_rep), EIPC_OK, "c0 rcvid still alive after bad flags");
  int st = -1;
  ASSERT_EQ(wait(&st), c0, "reap c0");
  ASSERT_EQ(st, 0, "c0 got good_rep");

  // Part B: Pre-queue [0x101 sync send, 0x102 async acall] in sendq, park in
  // IPC_RECV_EVENTS_ONLY, then arrive [0x103 sync call, 0x104 async acall] while
  // parked, wake via IPC_MSG_NOTIFY and IPC_MSG_ASYNC, then drain sendq FIFO!
  int down_ep = ipc_ep_create();
  ASSERT_EQ(down_ep >= 0, 1, "down_ep create");
  int down_w = ipc_cap_mint(down_ep, CAP_W, 0);
  struct cap_grant_spec dspec = { down_ep, CAP_R, 0 };
  int down_r = -1;
  int down_pid = fork_with_caps(&dspec, 1, &down_r);
  if(down_pid == 0){
    struct ipc_msg dmsg;
    ASSERT_EQ(ipc_recv(down_r, &dmsg), EIPC_OK, "down_srv recv");
    ASSERT_EQ(dmsg.type, IPC_MSG_REQUEST, "down_srv type");
    pause(2);
    struct ipc_reply_msg drep;
    memset(&drep, 0, sizeof(drep));
    drep.status = 314;
    drep.data[0] = dmsg.req.data[0] + 900;
    ASSERT_EQ(ipc_reply(dmsg.req.rcvid, &drep), EIPC_OK, "down_srv reply");
    ipc_close(down_r);
    exit(0);
  }
  ASSERT_EQ(ipc_close(down_ep), EIPC_OK, "close down_ep factory");

  int gate_ep = ipc_ep_create();
  int gate_r = ipc_cap_mint(gate_ep, CAP_R, 0);
  int gate_n = ipc_cap_mint(gate_ep, CAP_N, 0);
  ASSERT_EQ(ipc_close(gate_ep), EIPC_OK, "close gate_ep factory");

  // Sender 1: pre-queues sync ipc_send (0x101) into ep->sendq.
  int p1 = fork();
  ASSERT_EQ(p1 >= 0, 1, "events_only p1 fork");
  if(p1 == 0){
    ipc_close(ncap);
    ipc_close(down_w);
    ipc_close(gate_n);
    struct ipc_request_msg m1;
    memset(&m1, 0, sizeof(m1));
    m1.tag = 0x101;
    m1.data[0] = 11;
    if(ipc_send(wcap, &m1) != EIPC_OK)
      exit(1);
    ipc_close(wcap);
    exit(0);
  }
  pause(2);

  // Sender 2: pre-queues async ipc_acall (0x102), signals gate_n, then while
  // parent is parked in IPC_RECV_EVENTS_ONLY submits ipc_acall (0x103), spawns
  // sync ipc_call (0x104) + sync ipc_send (0x105) arrivals, and finally wakes
  // parent via ipc_notify(ncap, 0xBEEF01ULL)!
  int p2 = fork();
  ASSERT_EQ(p2 >= 0, 1, "events_only p2 fork");
  if(p2 == 0){
    ipc_close(down_w);
    int rep_ep = ipc_ep_create();
    if(rep_ep < 0)
      exit(10);
    int rep_r = ipc_cap_mint(rep_ep, CAP_R, 0);
    ipc_close(rep_ep);
    if(rep_r < 0)
      exit(11);

    struct ipc_request_msg a1;
    memset(&a1, 0, sizeof(a1));
    a1.tag = 0x102;
    a1.data[0] = 22;
    if(ipc_acall(wcap, rep_r, 0xA102ULL, &a1, 0, 0) != EIPC_OK)
      exit(12);
    if(ipc_notify(gate_n, 1ULL) != EIPC_OK)
      exit(13);
    ipc_close(gate_n);

    // Give parent time to enter BLOCKED_RECV with IPC_RECV_EVENTS_ONLY.
    pause(2);

    struct ipc_request_msg a2;
    memset(&a2, 0, sizeof(a2));
    a2.tag = 0x103;
    a2.data[0] = 33;
    if(ipc_acall(wcap, rep_r, 0xA103ULL, &a2, 0, 0) != EIPC_OK)
      exit(14);

    int p3 = fork();
    if(p3 < 0)
      exit(15);
    if(p3 == 0){
      ipc_close(ncap);
      struct ipc_request_msg cmsg;
      struct ipc_reply_msg crep;
      memset(&cmsg, 0, sizeof(cmsg));
      memset(&crep, 0, sizeof(crep));
      cmsg.tag = 0x104;
      cmsg.data[0] = 44;
      if(ipc_call(wcap, &cmsg, &crep) != EIPC_OK || crep.status != 404)
        exit(21);
      ipc_close(wcap);
      exit(0);
    }

    int p4 = fork();
    if(p4 < 0)
      exit(16);
    if(p4 == 0){
      ipc_close(ncap);
      struct ipc_request_msg smsg;
      memset(&smsg, 0, sizeof(smsg));
      smsg.tag = 0x105;
      smsg.data[0] = 55;
      if(ipc_send(wcap, &smsg) != EIPC_OK)
        exit(31);
      ipc_close(wcap);
      exit(0);
    }

    // Ensure p3 (ipc_call) and p4 (ipc_send) hit do_ipc_send while parent is
    // parked in IPC_RECV_EVENTS_ONLY, then fire IPC_MSG_NOTIFY to wake parent!
    pause(2);
    if(ipc_notify(ncap, 0xBEEF01ULL) != EIPC_OK)
      exit(17);
    ipc_close(ncap);
    ipc_close(wcap);

    // Reap both async completions once parent drains sendq.
    int got = 0;
    while(got < 2){
      struct ipc_async_done done[2];
      int n = acall_recv_reap(rep_r, done, 2);
      for(int k = 0; k < n; k++){
        if(done[k].ipc_ret != EIPC_OK)
          exit(18);
        if(done[k].cookie == 0xA102ULL && done[k].reply.status != 202)
          exit(19);
        if(done[k].cookie == 0xA103ULL && done[k].reply.status != 303)
          exit(20);
      }
      got += n;
    }
    ipc_close(rep_r);

    int sub_st = -1;
    if(wait(&sub_st) < 0 || sub_st != 0)
      exit(22);
    if(wait(&sub_st) < 0 || sub_st != 0)
      exit(23);
    exit(0);
  }
  ASSERT_EQ(ipc_close(gate_n), EIPC_OK, "parent close gate_n");

  struct ipc_msg gmsg;
  ASSERT_EQ(ipc_recv(gate_r, &gmsg), EIPC_OK, "wait pre-queue ready");
  ASSERT_EQ(ipc_close(gate_r), EIPC_OK, "close gate_r");

  // Park in IPC_RECV_EVENTS_ONLY with [0x101, 0x102] already in sendq:
  // must ignore sendq and sleep until 0xBEEF01ULL notification arrives!
  struct ipc_msg ev;
  memset(&ev, 0, sizeof(ev));
  ASSERT_EQ(ipc_recv_flags(rcap, &ev, IPC_RECV_EVENTS_ONLY), EIPC_OK,
            "EVENTS_ONLY wakes on IPC_MSG_NOTIFY");
  ASSERT_EQ(ev.type, IPC_MSG_NOTIFY, "EVENTS_ONLY delivered IPC_MSG_NOTIFY");
  ASSERT_EQ(ev.notify, 0xBEEF01ULL, "EVENTS_ONLY notify payload");

  // Submit downstream acall with rcap as reply_cap while 5 items remain in sendq,
  // and wake via IPC_MSG_ASYNC under IPC_RECV_EVENTS_ONLY (zero ipc_areap)!
  struct ipc_request_msg dreq;
  memset(&dreq, 0, sizeof(dreq));
  dreq.tag = 0xD0;
  dreq.data[0] = 77;
  ASSERT_EQ(ipc_acall(down_w, rcap, 0x7788ULL, &dreq, 0, 0), EIPC_OK,
            "submit downstream acall onto rcap");
  memset(&ev, 0, sizeof(ev));
  ASSERT_EQ(ipc_recv_flags(rcap, &ev, IPC_RECV_EVENTS_ONLY), EIPC_OK,
            "EVENTS_ONLY wakes on IPC_MSG_ASYNC");
  ASSERT_EQ(ev.type, IPC_MSG_ASYNC, "EVENTS_ONLY delivered IPC_MSG_ASYNC");
  ASSERT_EQ(ev.async.more, 0, "EVENTS_ONLY downstream more == 0");
  ASSERT_EQ(ev.async.cookie, 0x7788ULL, "downstream cookie");
  ASSERT_EQ(ev.async.ipc_ret, EIPC_OK, "downstream ipc_ret");
  ASSERT_EQ(ev.async.reply.status, 314, "downstream reply status");
  ASSERT_EQ(ev.async.reply.data[0], 977ULL, "downstream reply data");
  ASSERT_EQ(ipc_close(down_w), EIPC_OK, "close down_w");
  ASSERT_EQ(wait(&st), down_pid, "reap down_srv");
  ASSERT_EQ(st, 0, "down_srv clean exit");

  // Drain all 5 preserved sendq messages via normal ipc_recv (flags = 0).
  int seen_mask = 0;
  uint64 tag_sum = 0;
  for(int i = 0; i < 5; i++){
    memset(&msg, 0, sizeof(msg));
    ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_OK, "normal recv drains preserved sendq");
    ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "preserved sendq type");
    ASSERT_EQ(msg.req.badge, 0xE701ULL, "preserved sendq badge");
    if(i == 0)
      ASSERT_EQ(msg.req.tag, 0x101ULL, "FIFO head 0x101 preserved");
    if(i == 1)
      ASSERT_EQ(msg.req.tag, 0x102ULL, "FIFO second 0x102 preserved");
    if(i == 2)
      ASSERT_EQ(msg.req.tag, 0x103ULL, "FIFO third 0x103 preserved");
    int idx = (int)(msg.req.tag - 0x101ULL);
    ASSERT_EQ(idx >= 0 && idx < 5 && (seen_mask & (1 << idx)) == 0, 1,
              "unique sendq item");
    seen_mask |= (1 << idx);
    tag_sum += msg.req.tag * msg.req.data[0];

    if(msg.req.rcvid != 0){
      struct ipc_reply_msg srep;
      memset(&srep, 0, sizeof(srep));
      srep.status = (idx + 1) * 101;
      ASSERT_EQ(ipc_reply(msg.req.rcvid, &srep), EIPC_OK, "reply preserved caller");
    }
  }
  ASSERT_EQ(seen_mask, 0x1f, "all 5 sendq messages drained");
  ASSERT_EQ(tag_sum, 42845ULL, "all 5 sendq payloads intact");
  int w1 = wait(&st);
  int st2 = -1;
  int w2 = wait(&st2);
  ASSERT_EQ((w1 == p1 && w2 == p2) || (w1 == p2 && w2 == p1), 1,
            "reap p1 and p2 in either SMP order");
  ASSERT_EQ(st == 0 && st2 == 0, 1, "p1 and p2 clean exit");

  // Part C: Zero-event-producer EIPC_DEAD while CAP_W remains open!
  // 1) Child holds sole CAP_N briefly then closes it while parent sleeps in
  //    IPC_RECV_EVENTS_ONLY (and parent still holds wcap!).
  int nchild = fork();
  ASSERT_EQ(nchild >= 0, 1, "events_only nchild fork");
  if(nchild == 0){
    ipc_close(wcap);
    pause(2);
    ipc_close(ncap);
    exit(0);
  }
  ASSERT_EQ(ipc_close(ncap), EIPC_OK, "parent close ncap leaving sole ncap in nchild");
  ASSERT_EQ(ipc_recv_flags(rcap, &ev, IPC_RECV_EVENTS_ONLY), EIPC_DEAD,
            "EVENTS_ONLY wakes EIPC_DEAD when last CAP_N closes");
  ASSERT_EQ(wait(&st), nchild, "reap nchild");
  ASSERT_EQ(st, 0, "nchild clean exit");

  // 2) Immediate EIPC_DEAD on EVENTS_ONLY while wcap is still open, yet normal
  //    ipc_send + ipc_recv on wcap/rcap still succeeds!
  ASSERT_EQ(ipc_recv_flags(rcap, &ev, IPC_RECV_EVENTS_ONLY), EIPC_DEAD,
            "EVENTS_ONLY immediate EIPC_DEAD with only CAP_W open");
  int wchild = fork();
  ASSERT_EQ(wchild >= 0, 1, "events_only surviving CAP_W sender");
  if(wchild == 0){
    struct ipc_request_msg wm;
    memset(&wm, 0, sizeof(wm));
    wm.tag = 0x909ULL;
    if(ipc_send(wcap, &wm) != EIPC_OK)
      exit(1);
    ipc_close(wcap);
    exit(0);
  }
  ASSERT_EQ(ipc_close(wcap), EIPC_OK, "parent close wcap");
  ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_OK, "normal recv still works on surviving CAP_W");
  ASSERT_EQ(msg.type, IPC_MSG_REQUEST, "normal recv type after EVENTS_ONLY EIPC_DEAD");
  ASSERT_EQ(msg.req.tag, 0x909ULL, "normal recv tag after EVENTS_ONLY EIPC_DEAD");
  ASSERT_EQ(ipc_recv(rcap, &msg), EIPC_DEAD, "final normal EOF after last CAP_W closes");
  ASSERT_EQ(wait(&st), wchild, "reap wchild");
  ASSERT_EQ(st, 0, "wchild clean exit");
  ASSERT_EQ(ipc_close(rcap), EIPC_OK, "close rcap");

  // 3) Pending compq completion on a zero-producer CAP_R-only endpoint MUST drain
  //    via IPC_RECV_EVENTS_ONLY before returning EIPC_DEAD EOF!
  int eof_srv_ep = ipc_ep_create();
  int eof_srv_w = ipc_cap_mint(eof_srv_ep, CAP_W, 0);
  struct cap_grant_spec eof_spec = { eof_srv_ep, CAP_R, 0 };
  int eof_srv_r = -1;
  int eof_srv_pid = fork_with_caps(&eof_spec, 1, &eof_srv_r);
  if(eof_srv_pid == 0){
    struct ipc_msg em;
    struct ipc_reply_msg er;
    memset(&er, 0, sizeof(er));
    if(ipc_recv(eof_srv_r, &em) == EIPC_OK && em.type == IPC_MSG_REQUEST){
      er.status = 707;
      (void)ipc_reply(em.req.rcvid, &er);
    }
    ipc_close(eof_srv_r);
    exit(0);
  }
  ASSERT_EQ(ipc_close(eof_srv_ep), EIPC_OK, "close eof_srv_ep");
  int eof_rep_ep = ipc_ep_create();
  int eof_rep_r = ipc_cap_mint(eof_rep_ep, CAP_R, 0);
  ASSERT_EQ(ipc_close(eof_rep_ep), EIPC_OK, "close eof_rep_ep leaving CAP_R only");
  memset(&dreq, 0, sizeof(dreq));
  dreq.tag = 0xE0F;
  ASSERT_EQ(ipc_acall(eof_srv_w, eof_rep_r, 0xE0F1ULL, &dreq, 0, 0), EIPC_OK,
            "submit acall onto zero-producer CAP_R");
  ASSERT_EQ(ipc_close(eof_srv_w), EIPC_OK, "close eof_srv_w");
  ASSERT_EQ(wait(&st), eof_srv_pid, "wait eof_srv_pid so compq populated & ep_async_refs==0");
  ASSERT_EQ(st, 0, "eof_srv_pid clean exit");
  memset(&ev, 0, sizeof(ev));
  ASSERT_EQ(ipc_recv_flags(eof_rep_r, &ev, IPC_RECV_EVENTS_ONLY), EIPC_OK,
            "EVENTS_ONLY drains queued compq item before EIPC_DEAD");
  ASSERT_EQ(ev.type, IPC_MSG_ASYNC, "EVENTS_ONLY compq-before-EOF type");
  ASSERT_EQ(ev.async.cookie, 0xE0F1ULL, "EVENTS_ONLY compq-before-EOF cookie");
  ASSERT_EQ(ev.async.more, 0, "EVENTS_ONLY compq-before-EOF more == 0");
  ASSERT_EQ(ev.async.reply.status, 707, "EVENTS_ONLY compq-before-EOF status");
  ASSERT_EQ(ipc_recv_flags(eof_rep_r, &ev, IPC_RECV_EVENTS_ONLY), EIPC_DEAD,
            "EVENTS_ONLY returns EIPC_DEAD after compq drained");
  ASSERT_EQ(ipc_recv(eof_rep_r, &ev), EIPC_DEAD,
            "normal recv returns EIPC_DEAD after compq drained");
  ASSERT_EQ(ipc_close(eof_rep_r), EIPC_OK, "close eof_rep_r");

  printf("OK (sum=%lu)\n", tag_sum);
}

// 19. Test user-space timerd (SYS_timer_ctl privilege gate, sync/async sleep,
//     0-tick fast path, FORK_CLEAN_CAPS cache reset, >40-timer dynamic sbrk
//     min-heap growth + killed-sleeper GC reclamation) & wait_nohang() / orphan reap
static void
test_timerd_and_wait_nohang(void)
{
  printf("[19/19] testing timerd (SYS_timer_ctl, min-heap sbrk reclaim) & wait_nohang... ");

  // 1. SYS_timer_ctl privilege isolation: unprivileged callers are denied at
  //    the syscall_mask gate and cannot self-delegate SYSCALL_MASK_TIMER.
  int ep_raw = ipc_ep_create();
  ASSERT_EQ(ep_raw >= 0, 1, "timer priv ep_create");
  int rcap = ipc_cap_mint(ep_raw, CAP_R, 0);
  int wcap = ipc_cap_mint(ep_raw, CAP_W, 0);
  ASSERT_EQ(rcap >= 0 && wcap >= 0, 1, "timer priv mint r/w");
  ASSERT_EQ(timer_ctl(rcap, TIMER_NOTIFY_TICK, TIMER_DEADLINE_NONE), -1,
            "unprivileged timer_ctl(CAP_R) denied");
  ASSERT_EQ(timer_ctl(wcap, TIMER_NOTIFY_TICK, 0), -1,
            "unprivileged timer_ctl(CAP_W) denied");
  ASSERT_EQ(timer_ctl(-1, 0, 0), -1,
            "unprivileged timer_ctl(bad args) denied");

  struct proc_priv priv;
  memset(&priv, 0, sizeof(priv));
  priv.syscall_mask = SYSCALL_MASK_BASE | SYSCALL_MASK_TIMER;
  ASSERT_EQ(proc_set_priv(getpid(), &priv), -1,
            "unprivileged proc_set_priv(SYSCALL_MASK_TIMER) denied");
  ASSERT_EQ(ipc_close(wcap), EIPC_OK, "timer priv close wcap");
  ASSERT_EQ(ipc_close(rcap), EIPC_OK, "timer priv close rcap");
  ASSERT_EQ(ipc_close(ep_raw), EIPC_OK, "timer priv close ep_raw");

  // 2. timerd PING, invalid opcode, 0-tick fast path & FORK_CLEAN_CAPS cache reset.
  int tcap = timerd_cap();
  ASSERT_EQ(tcap >= 0, 1, "timerd_cap resolved");
  struct ipc_request_msg treq;
  struct ipc_reply_msg trep;
  memset(&treq, 0, sizeof(treq));
  memset(&trep, 0, sizeof(trep));
  treq.tag = TIMER_OP_PING;
  ASSERT_EQ(ipc_call(tcap, &treq, &trep), EIPC_OK, "TIMER_OP_PING call");
  ASSERT_EQ(trep.status, 0, "TIMER_OP_PING status 0");

  memset(&treq, 0, sizeof(treq));
  memset(&trep, 0, sizeof(trep));
  treq.tag = 0x9999ULL;
  ASSERT_EQ(ipc_call(tcap, &treq, &trep), EIPC_OK, "timerd unknown op call");
  ASSERT_EQ(trep.status, EIPC_INVAL, "timerd unknown op returns EIPC_INVAL");

  ASSERT_EQ(pause(0), 0, "pause(0) fast path");
  ASSERT_EQ(pause(-5), 0, "pause(-5) clamps to 0");

  int clean_pid = proc_fork_cfg(FORK_CLEAN_CAPS, PROC_TIER_FREE, 0, 0);
  ASSERT_EQ(clean_pid >= 0, 1, "FORK_CLEAN_CAPS child for timerd cache reset");
  if(clean_pid == 0){
    if(timerd_cap() != EIPC_NOENT || srvd_cap() != EIPC_NOENT)
      exit(1);
    if(pause(1) != -1 || findsrvpid("init") != -1)
      exit(2);
    exit(0);
  }
  int st = -1;
  ASSERT_EQ(wait(&st), clean_pid, "reap FORK_CLEAN_CAPS timerd child");
  ASSERT_EQ(st, 0, "FORK_CLEAN_CAPS invalidated cached_timerd_cap");

  // 3. Concurrent sync pause(3) + out-of-order async TIMER_OP_SLEEP accuracy.
  int rep_raw = ipc_ep_create();
  ASSERT_EQ(rep_raw >= 0, 1, "async timer rep_ep");
  int rep_r = ipc_cap_mint(rep_raw, CAP_R, 0);
  ASSERT_EQ(ipc_close(rep_raw), EIPC_OK, "close async timer rep_ep factory");
  ASSERT_EQ(rep_r >= 0, 1, "async timer rep_r");

  int sync_sleeper = fork();
  ASSERT_EQ(sync_sleeper >= 0, 1, "fork sync sleeper");
  if(sync_sleeper == 0){
    ipc_close(rep_r);
    uint s0 = (uint)uptime();
    if(pause(3) != 0)
      exit(1);
    if((uint)uptime() - s0 < 3U)
      exit(2);
    exit(0);
  }

  const uint deltas[5] = { 4, 0, 2, 1, 3 };
  uint submit_ticks[5];
  for(int i = 0; i < 5; i++){
    submit_ticks[i] = (uint)uptime();
    memset(&treq, 0, sizeof(treq));
    treq.tag = TIMER_OP_SLEEP;
    treq.data[0] = deltas[i];
    ASSERT_EQ(ipc_acall(tcap, rep_r, 0x7000ULL + (uint64)i, &treq, 0, 0),
              EIPC_OK, "submit async TIMER_OP_SLEEP");
  }

  int seen = 0;
  uint prev_dl = 0;
  int got_cnt = 0;
  while(got_cnt < 5){
    struct ipc_async_done done[5];
    int n = acall_recv_reap(rep_r, done, 5);
    uint now = (uint)uptime();
    for(int k = 0; k < n; k++){
      int idx = (int)(done[k].cookie - 0x7000ULL);
      ASSERT_EQ(idx >= 0 && idx < 5 && (seen & (1 << idx)) == 0, 1,
                "unique async timer completion");
      seen |= (1 << idx);
      ASSERT_EQ(done[k].ipc_ret, EIPC_OK, "async timer ipc_ret");
      ASSERT_EQ(done[k].reply.status, 0, "async timer reply status");
      ASSERT_EQ(now - submit_ticks[idx] >= deltas[idx], 1,
                "async timer respected minimum tick delta");
      uint dl = submit_ticks[idx] + deltas[idx];
      if(got_cnt > 0)
        ASSERT_EQ(dl + 1U >= prev_dl, 1, "min-heap wakeup order monotonic");
      prev_dl = dl;
      got_cnt++;
    }
  }
  ASSERT_EQ(seen, 0x1f, "all 5 async timers completed");
  ASSERT_EQ(ipc_close(rep_r), EIPC_OK, "close async timer rep_r");
  ASSERT_EQ(wait(&st), sync_sleeper, "reap sync sleeper");
  ASSERT_EQ(st, 0, "sync pause(3) accurate");

  // 4. >40 concurrent timers (48 async + 4 killed long-deadline pause(5000) = 52 > 32)
  //    forcing dynamic sbrk min-heap growth, killed-sleeper GC, and exact page reclaim.
  (void)measure_free_pages_and_oom(0);
  int free0 = measure_free_pages_and_oom(0);

  int gate_raw = ipc_ep_create();
  int gate_r = ipc_cap_mint(gate_raw, CAP_R, 0);
  int gate_w = ipc_cap_mint(gate_raw, CAP_W, 0);
  ASSERT_EQ(ipc_close(gate_raw), EIPC_OK, "close timer gate factory");
  ASSERT_EQ(gate_r >= 0 && gate_w >= 0, 1, "mint timer gate r/w");

  int kpids[4];
  for(int i = 0; i < 4; i++){
    kpids[i] = fork();
    ASSERT_EQ(kpids[i] >= 0, 1, "fork long sleeper to kill");
    if(kpids[i] == 0){
      ipc_close(gate_w);
      (void)pause(5000);
      exit(0);
    }
  }

  int wpids[3];
  for(int w = 0; w < 3; w++){
    wpids[w] = fork();
    ASSERT_EQ(wpids[w] >= 0, 1, "fork 16-timer burst worker");
    if(wpids[w] == 0){
      int wr_raw = ipc_ep_create();
      if(wr_raw < 0)
        exit(10);
      int wr = ipc_cap_mint(wr_raw, CAP_R, 0);
      ipc_close(wr_raw);
      if(wr < 0)
        exit(11);

      for(int i = 0; i < NIPC_ASYNC_PER_PROC; i++){
        struct ipc_request_msg sreq;
        memset(&sreq, 0, sizeof(sreq));
        sreq.tag = TIMER_OP_SLEEP;
        sreq.data[0] = (uint64)(3 + (i % 3));
        if(ipc_acall(tcap, wr, 0x8000ULL + (uint64)i, &sreq, 0, 0) != EIPC_OK)
          exit(20 + i);
      }

      struct ipc_request_msg greq;
      struct ipc_reply_msg grep;
      memset(&greq, 0, sizeof(greq));
      greq.tag = 1;
      if(ipc_call(gate_w, &greq, &grep) != EIPC_OK)
        exit(40);
      ipc_close(gate_w);

      int wgot = 0;
      while(wgot < NIPC_ASYNC_PER_PROC){
        struct ipc_async_done wdone[8];
        int n = acall_recv_reap(wr, wdone, 8);
        for(int k = 0; k < n; k++){
          if(wdone[k].ipc_ret != EIPC_OK || wdone[k].reply.status != 0)
            exit(50);
        }
        wgot += n;
      }
      ipc_close(wr);
      exit(0);
    }
  }
  ASSERT_EQ(ipc_close(gate_w), EIPC_OK, "parent close gate_w");

  // Hold all 3 workers (48 timers) + 4 long sleepers = 52 timers live simultaneously.
  pause(1);
  uint64 grcvids[3];
  for(int w = 0; w < 3; w++){
    struct ipc_msg gm;
    ASSERT_EQ(ipc_recv(gate_r, &gm), EIPC_OK, "recv worker 16-timer barrier");
    ASSERT_EQ(gm.type, IPC_MSG_REQUEST, "worker timer barrier type");
    grcvids[w] = gm.req.rcvid;
  }

  // Kill all 4 pause(5000) sleepers while dynamic heap is expanded, then release workers.
  for(int i = 0; i < 4; i++)
    ASSERT_EQ(kill(kpids[i]), 0, "kill pause(5000) sleeper");

  struct ipc_reply_msg ok_rep;
  memset(&ok_rep, 0, sizeof(ok_rep));
  for(int w = 0; w < 3; w++)
    ASSERT_EQ(ipc_reply(grcvids[w], &ok_rep), EIPC_OK, "release timer burst worker");
  ASSERT_EQ(ipc_close(gate_r), EIPC_OK, "close gate_r");

  for(int i = 0; i < 7; i++){
    int rp = wait(&st);
    ASSERT_EQ(rp > 0, 1, "reap timer burst/killed child");
    (void)wpids;
  }

  // Trigger PING so timerd sweeps any remaining dead rcvids and shrinks to static_buf.
  memset(&treq, 0, sizeof(treq));
  memset(&trep, 0, sizeof(trep));
  treq.tag = TIMER_OP_PING;
  ASSERT_EQ(ipc_call(tcap, &treq, &trep), EIPC_OK, "post-burst TIMER_OP_PING");
  ASSERT_EQ(trep.status, 0, "post-burst TIMER_OP_PING status");

  int free1 = measure_free_pages_and_oom(0);
  ASSERT_EQ(free1, free0, "timerd dynamic min-heap reclaimed 100% of sbrk pages");

  // 5. wait_nohang() semantics & event-driven init orphan reaping.
  int wst = -1;
  ASSERT_EQ(wait_nohang(&wst), -1, "wait_nohang with no children returns -1");

  memset(&treq, 0, sizeof(treq));
  memset(&trep, 0, sizeof(trep));
  treq.tag = PM_OP_WAIT;
  treq.data[0] = 0x2ULL;
  ASSERT_EQ(ipc_call(procd_cap(), &treq, &trep), EIPC_OK, "PM_OP_WAIT bad flag call");
  ASSERT_EQ(trep.status, -1, "PM_OP_WAIT rejects unknown low flag");
  treq.data[0] = (1ULL << 32);
  ASSERT_EQ(ipc_call(procd_cap(), &treq, &trep), EIPC_OK, "PM_OP_WAIT high flag call");
  ASSERT_EQ(trep.status, -1, "PM_OP_WAIT rejects unknown high flag");

  int nh_child = fork();
  ASSERT_EQ(nh_child >= 0, 1, "fork wait_nohang child");
  if(nh_child == 0){
    pause(3);
    exit(42);
  }
  ASSERT_EQ(wait_nohang(&wst), 0, "wait_nohang returns 0 immediately while child alive");
  ASSERT_EQ(wait_nohang(0), 0, "wait_nohang(NULL) returns 0 while child alive");

  int got_nh = 0;
  for(int tries = 0; tries < 40; tries++){
    got_nh = wait_nohang(&wst);
    if(got_nh != 0)
      break;
    pause(1);
  }
  ASSERT_EQ(got_nh, nh_child, "wait_nohang reaped exited child");
  ASSERT_EQ(wst, 42, "wait_nohang wrote exit status 42");
  ASSERT_EQ(wait_nohang(&wst), -1, "wait_nohang returns -1 once no children remain");

  // Spawn an orphan grandchild and verify event-driven init reaps it non-blockingly.
  int mid = fork();
  ASSERT_EQ(mid >= 0, 1, "fork middle parent for orphan test");
  if(mid == 0){
    int gc = fork();
    if(gc < 0)
      exit(1);
    if(gc == 0){
      pause(1);
      exit(7);
    }
    exit(0);
  }
  ASSERT_EQ(wait(&wst), mid, "reap middle parent");
  ASSERT_EQ(wst, 0, "middle parent exit 0");

  int orphan_clean = 0;
  static struct pm_proc_info olist[NPROC];
  for(int tries = 0; tries < 40; tries++){
    pause(1);
    int n = proclist(olist, NPROC);
    int any_zombie = 0;
    for(int i = 0; i < n; i++){
      if(olist[i].ppid == 1 && olist[i].state == PM_STATE_ZOMBIE)
        any_zombie = 1;
    }
    if(!any_zombie && tries >= 2){
      orphan_clean = 1;
      break;
    }
  }
  ASSERT_EQ(orphan_clean, 1, "event-driven init reaped reparented orphan via wait_nohang");
  ASSERT_EQ(measure_free_pages_and_oom(0), free0,
            "zero pages leaked after orphan reap");

  printf("OK\n");
}

int
main(int argc, char *argv[])
{
  if(argc >= 2 && strcmp(argv[1], "--exec-cap-probe") == 0)
    exit(run_exec_cap_probe());
  if(argc >= 2 && strcmp(argv[1], "--exec-async-probe") == 0)
    exit(run_exec_async_probe());

  printf("=== xv6 Microkernel IPC Test Suite ===\n");
  test_cap_permissions_and_badge();
  test_sync_send_recv_eof();
  test_concurrent_rpc();
  test_chained_three_tier_rpc();
  test_kill_and_crash_recovery();
  test_async_notifications();
  test_deferred_multi_reply_and_aba();
  test_irq_routing_and_bench();
  test_call_grant_multi_slot_and_fs_pipeline();
  test_ipc_grant_safety_cow_lazy_and_kill();
  test_cap_grant_rw_supervisor_isolation();
  test_frozen_ipc_cap_grant_and_abort();
  test_aud02_restart_epoch_aba();
  test_ipc_topology_tier_truncation();
  test_cap_name_table_and_inheritance();
  test_audit_p1_regressions();
  test_async_call_primitive();
  test_dynamic_ep_and_async_pools();
  test_ipc_recv_events_only();
  test_timerd_and_wait_nohang();
  printf("=== ALL IPC TESTS PASSED! ===\n");
  exit(0);
}
