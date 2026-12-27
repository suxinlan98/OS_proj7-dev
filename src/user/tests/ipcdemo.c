// SPDX-License-Identifier: BSD-2-Clause
// Lightweight user-space IPC mechanism & security demonstration harness.
// Uses only existing pure-mechanism microkernel IPC syscalls (zero kernel edits).
// Emits machine-parseable [ipcdemo] BEGIN/ACTOR/PHASE/CHECK/END records.

#include "kernel/include/types.h"
#include "kernel/include/param.h"
#include "kernel/include/ipc.h"
#include "abi/pm_abi.h"
#include "user/lib/user.h"

#define DEMO_ASYNC_N  6
#define DEMO_CRASH_N  3
#define DEMO_BENCH_N  2000

// ---- Shared Structures & Helpers ----

struct cap_grant_spec {
  int    src_cap;
  uint32 rights;
  uint64 badge;
};

struct badge_child_report {
  int    clofork_master_rc;
  int    clofork_gw_rc;
  int    recv_on_w_rc;
  int    call_rc;
  uint64 obs_badge;
  uint64 obs_tag;
  uint32 obs_type;
  int    obs_sender_pid;
};

struct topo_leaf_report {
  int leaf_tier;
  int leaf_set_tier_rc;
  int leaf_lower_rc;
  int up_mid_rc;
  int up_cli_rc;
  int up_notify_rc;
};

struct topo_mid_report {
  int mid_tier;
  int mid_set_tier_rc;
  int mid_svc_tier_rc;
  int mid_lower_rc;
  int self_rc;
  int lat_rc;
  int mid_up_cli_rc;
  int down_rc;
  int leaf_pid;
  int leaf_wait_ok;
  struct topo_leaf_report leaf;
};

struct grant_srv_report {
  int read_ro_rc;
  int write_ro_rc;
  int oob_rc;
  int read_wo_rc;
  int write_wo_rc;
  int after_reply_rc;
  int grant0_len;
  int grant0_flags;
  int grant1_len;
  int grant1_flags;
};

// Keep large I/O and process-table buffers in static BSS to stay well inside USERSTACK.
static struct pm_proc_info demo_plist[NPROC];
static char  grant_ro_buf[64];
static char  grant_wo_buf[64];
static char  grant_srv_tmp[128];
static uchar async_sync_buf[64];
static uchar async_out_buf[DEMO_ASYNC_N][64];
static struct ipc_request_msg async_srv_reqs[DEMO_ASYNC_N];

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

static void
emit_check(const char *casename, const char *id, const char *op,
           int rc, int expect, int ok, const char *detail)
{
  printf("[ipcdemo] CHECK case=%s id=%s op=%s rc=%d expect=%d ok=%d detail=%s\n",
         casename, id, op, rc, expect, ok ? 1 : 0, detail);
}

static int
query_pid_tier(int pid)
{
  int n = proclist(demo_plist, NPROC);
  if(n < 0)
    return -1;
  for(int i = 0; i < n; i++){
    if(demo_plist[i].pid == pid)
      return demo_plist[i].tier;
  }
  return -1;
}

static int
query_self_tier(void)
{
  return query_pid_tier(getpid());
}

// Spawn a child process via procd's atomic FROZEN assembly (proc_fork_cfg),
// optionally locking/elevating its topology tier and delegating specs[0..nspecs-1]
// prior to scheduling (no CAP_R or CAP_GRANT_* ever crosses fork).
// Preserves core runtime capabilities (vfsd, procd, timerd, srvd) in the child
// while closing parent-private test capabilities.
static int
fork_with_caps_tiered(const struct cap_grant_spec *specs, int nspecs,
                      int *out_slots, int tier)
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
    pm_specs[i].name[1] = 'f';
    pm_specs[i].name[2] = 'g';
    pm_specs[i].name[3] = '.';
    pm_specs[i].name[4] = (char)('0' + i);
    pm_specs[i].name[5] = '\0';
  }

  int pid = proc_fork_cfg(0, tier, nspecs > 0 ? pm_specs : 0, nspecs);
  if(pid < 0)
    return -1;
  if(pid == 0){
    int vcap = vfs_cap();
    int pcap = procd_cap();
    int tcap = timerd_cap();
    int scap = srvd_cap();
    // Clear temp "_fg.<idx>" names from proc_fork_cfg and drop non-requested test caps.
    for(int i = 0; i < nspecs; i++){
      char cname[8] = { '_', 'f', 'g', '.', (char)('0' + i), '\0' };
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

// =========================================================================
// Case 1: Capability rights, unique CAP_R, fork CLOFORK & unforgeable Badge
// =========================================================================
static int
demo_badge(void)
{
  int t0 = uptime();
  int all_ok = 1;
  printf("[ipcdemo] BEGIN case=badge\n");

  int master = ipc_ep_create();
  if(master < 0){
    printf("[ipcdemo] END case=badge ok=0 ticks=0\n");
    return 1;
  }

  struct ipc_msg dummy;
  memset(&dummy, 0, sizeof(dummy));
  int factory_rc = ipc_recv(master, &dummy);

  struct cap_grant_spec srv_spec = { master, CAP_R, 0 };
  int srv_recv = -1;
  int srv_pid = fork_with_caps_tiered(&srv_spec, 1, &srv_recv, PROC_TIER_FREE);
  if(srv_pid == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));
    if(ipc_recv(srv_recv, &msg) == EIPC_OK &&
       msg.type == IPC_MSG_REQUEST && msg.req.rcvid != 0){
      rep.status = EIPC_OK;
      rep.data[0] = msg.req.badge;
      rep.data[1] = msg.req.tag;
      rep.data[2] = (uint64)msg.req.sender_pid;
      rep.data[3] = (uint64)msg.type;
      ipc_reply(msg.req.rcvid, &rep);
    }
    ipc_close(srv_recv);
    exit(0);
  }
  if(srv_pid < 0){
    ipc_close(master);
    printf("[ipcdemo] END case=badge ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }

  // Second CAP_R must be rejected with EIPC_BUSY while server holds sole CAP_R.
  int second_r_rc = ipc_cap_mint(master, CAP_R, 0);

  // Scoped CAP_GRANT_W enforces monotonic badge (cannot alter or clear).
  int scoped_gw = ipc_cap_mint(master, CAP_GRANT_W, 0xCAFE1234ULL);
  int forge_mint_rc = ipc_cap_mint(scoped_gw, CAP_W, 0x9999ULL);
  int clear_mint_rc = ipc_cap_mint(scoped_gw, CAP_W, 0);
  int cli_w = ipc_cap_mint(scoped_gw, CAP_W, 0xCAFE1234ULL);

  int rp[2];
  if(pipe(rp) < 0){
    ipc_close(cli_w);
    ipc_close(scoped_gw);
    ipc_close(master);
    kill(srv_pid);
    wait(0);
    printf("[ipcdemo] END case=badge ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }

  int cli_pid = fork();
  if(cli_pid < 0){
    close(rp[0]);
    close(rp[1]);
    ipc_close(cli_w);
    ipc_close(scoped_gw);
    ipc_close(master);
    kill(srv_pid);
    wait(0);
    printf("[ipcdemo] END case=badge ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }
  if(cli_pid == 0){
    close(rp[0]);
    struct badge_child_report rep;
    memset(&rep, 0, sizeof(rep));

    // CAP_GRANT_* must NOT survive fork() (CLOFORK).
    rep.clofork_master_rc = ipc_close(master);
    rep.clofork_gw_rc = ipc_close(scoped_gw);

    // CAP_W cannot receive.
    struct ipc_msg m;
    memset(&m, 0, sizeof(m));
    rep.recv_on_w_rc = ipc_recv(cli_w, &m);

    // Forge outgoing badge & sender_pid with a high-bit 64-bit tag; kernel must
    // overwrite identity fields while preserving all 64 bits of user req.tag.
    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.tag = (1ULL << 63) | 42ULL;
    req.badge = 0xDEADBEEFULL;
    req.sender_pid = 0x7777;
    req.data[0] = 0x1234;
    rep.call_rc = ipc_call(cli_w, &req, &resp);
    rep.obs_badge = resp.data[0];
    rep.obs_tag = resp.data[1];
    rep.obs_sender_pid = (int)resp.data[2];
    rep.obs_type = (uint32)resp.data[3];

    write_all(rp[1], &rep, sizeof(rep));
    close(rp[1]);
    ipc_close(cli_w);
    exit(0);
  }

  close(rp[1]);
  struct badge_child_report crep;
  memset(&crep, 0, sizeof(crep));
  int got_rep = (read_all(rp[0], &crep, sizeof(crep)) == 0);
  close(rp[0]);

  ipc_close(cli_w);
  ipc_close(scoped_gw);
  ipc_close(master);

  int st1 = -1, st2 = -1;
  wait(&st1);
  wait(&st2);

  printf("[ipcdemo] ACTOR case=badge role=broker pid=%d tier=0\n", getpid());
  printf("[ipcdemo] ACTOR case=badge role=client pid=%d tier=0\n", cli_pid);
  printf("[ipcdemo] ACTOR case=badge role=server pid=%d tier=0\n", srv_pid);

  int ok1 = (factory_rc == EIPC_PERM);
  int ok2 = (second_r_rc == EIPC_BUSY);
  int ok3 = (forge_mint_rc == EIPC_PERM && clear_mint_rc == EIPC_PERM);
  int ok4 = (got_rep && crep.clofork_master_rc == EIPC_INVAL && crep.clofork_gw_rc == EIPC_INVAL);
  int ok5 = (got_rep && crep.recv_on_w_rc == EIPC_PERM);
  int ok6 = (got_rep && crep.call_rc == EIPC_OK &&
             crep.obs_badge == 0xCAFE1234ULL &&
             crep.obs_type == IPC_MSG_REQUEST &&
             crep.obs_tag == ((1ULL << 63) | 42ULL) &&
             crep.obs_sender_pid == cli_pid);

  emit_check("badge", "factory_deny", "ipc_recv(factory)", factory_rc, EIPC_PERM, ok1,
             "EIPC_PERM,control_plane_only");
  emit_check("badge", "single_cap_r", "ipc_cap_mint(CAP_R#2)", second_r_rc, EIPC_BUSY, ok2,
             "EIPC_BUSY,sole_receiver_enforced");
  emit_check("badge", "badge_forge_mint", "ipc_cap_mint(0x9999)", forge_mint_rc, EIPC_PERM, ok3,
             clear_mint_rc == EIPC_PERM ? "EIPC_PERM,clear_also=-4" : "clear_mismatch");
  emit_check("badge", "clofork_strip", "fork()+ipc_close(master)", crep.clofork_master_rc, EIPC_INVAL, ok4,
             "EIPC_INVAL,CAP_GRANT_stripped");
  emit_check("badge", "recv_on_cap_w", "ipc_recv(CAP_W)", crep.recv_on_w_rc, EIPC_PERM, ok5,
             "EIPC_PERM,send_right_only");

  printf("[ipcdemo] CHECK case=badge id=kernel_badge_stamp op=ipc_call(forged=0xDEADBEEF) rc=%d expect=%d ok=%d detail=stamped=0x%lx,type=%u,sender_pid=%d\n",
         crep.call_rc, EIPC_OK, ok6 ? 1 : 0,
         crep.obs_badge, crep.obs_type, crep.obs_sender_pid);

  all_ok = ok1 && ok2 && ok3 && ok4 && ok5 && ok6 && st1 == 0 && st2 == 0;
  printf("[ipcdemo] END case=badge ok=%d ticks=%d\n", all_ok ? 1 : 0, uptime() - t0);
  return all_ok ? 0 : 1;
}

// =========================================================================
// Case 2: EIPC_TOPO strict DAG deadlock truncation, pre-start monotonic
//         sub-DAG elevation (Client:0 -> Mid:20 -> Leaf:30 + Sib:20), & CAP_N
// =========================================================================
static int
demo_topo(void)
{
  int t0 = uptime();
  printf("[ipcdemo] BEGIN case=topo\n");

  int cli_tier = query_self_tier();
  // Unprivileged user process cannot claim service tier >= PROC_TIER_SVC_MIN (100)
  // via proc_fork_cfg(), nor invoke kernel proc_set_tier() directly (syscall_mask).
  int svc_tier_rc = proc_fork_cfg(0, PROC_TIER_SVC_MIN, 0, 0);
  int cli_set_tier_rc = proc_set_tier(0, 20);

  int mid_ep = ipc_ep_create();
  int sib_ep = ipc_ep_create();
  int up_ep = ipc_ep_create();
  if(mid_ep < 0 || sib_ep < 0 || up_ep < 0){
    if(mid_ep >= 0) ipc_close(mid_ep);
    if(sib_ep >= 0) ipc_close(sib_ep);
    if(up_ep >= 0) ipc_close(up_ep);
    printf("[ipcdemo] END case=topo ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }

  int up_recv = ipc_cap_mint(up_ep, CAP_R, 0);
  int mid_cli = ipc_cap_mint(mid_ep, CAP_W, 0x20);
  int sib_pin = ipc_cap_mint(sib_ep, CAP_W, 0);

  // Sibling at tier 20 (stays alive until sib_pin & Mid's sib_w close).
  struct cap_grant_spec sib_spec = { sib_ep, CAP_R, 0 };
  int sib_r = -1;
  int sib_pid = fork_with_caps_tiered(&sib_spec, 1, &sib_r, 20);
  if(sib_pid == 0){
    struct ipc_msg smsg;
    ipc_recv(sib_r, &smsg);
    ipc_close(sib_r);
    exit(0);
  }

  int sib_tier = (sib_pid > 0) ? query_pid_tier(sib_pid) : -1;

  // Mid at tier 20: verifies proclist() tier==20, direct proc_set_tier denial,
  // service-tier & non-monotonic tier-lowering denial (20->15), self(20->20),
  // lateral(20->Sib:20), and upward(20->Cli:0) EIPC_TOPO truncation, then
  // monotonically elevates sub-DAG child Leaf:30 via proc_fork_cfg(0, 30, ...)
  // and completes downward ipc_call(Mid:20 -> Leaf:30).
  struct cap_grant_spec mid_specs[5] = {
    { mid_ep, CAP_R, 0 },
    { mid_ep, CAP_W, 0x3020 },
    { sib_ep, CAP_W, 0 },
    { up_ep,  CAP_W, 0x3000 },
    { up_ep,  CAP_N, 0 },
  };
  int mid_slots[5];
  int mid_pid = fork_with_caps_tiered(mid_specs, 5, mid_slots, 20);
  if(mid_pid == 0){
    int mid_r      = mid_slots[0];
    int mid_self_w = mid_slots[1];
    int sib_w      = mid_slots[2];
    int up_w       = mid_slots[3];
    int up_n       = mid_slots[4];

    struct ipc_msg mmsg;
    struct ipc_request_msg dreq;
    struct ipc_reply_msg drep, mrep;
    memset(&dreq, 0, sizeof(dreq));
    memset(&drep, 0, sizeof(drep));
    memset(&mrep, 0, sizeof(mrep));

    if(ipc_recv(mid_r, &mmsg) == EIPC_OK && mmsg.type == IPC_MSG_REQUEST){
      struct topo_mid_report trep;
      memset(&trep, 0, sizeof(trep));

      trep.mid_tier = query_self_tier();
      trep.mid_set_tier_rc = proc_set_tier(0, 25);
      trep.mid_svc_tier_rc = proc_fork_cfg(0, PROC_TIER_SVC_MIN, 0, 0);
      trep.mid_lower_rc = proc_fork_cfg(0, 15, 0, 0);

      dreq.tag = 0xBAD2;
      trep.self_rc = ipc_call(mid_self_w, &dreq, &drep);
      trep.lat_rc = ipc_call(sib_w, &dreq, &drep);
      trep.mid_up_cli_rc = ipc_call(up_w, &dreq, &drep);

      int leaf_ep = ipc_ep_create();
      int leaf_w = (leaf_ep >= 0) ? ipc_cap_mint(leaf_ep, CAP_W, 0x2030) : -1;
      if(leaf_ep >= 0 && leaf_w >= 0){
        struct pm_cap_spec lspec;
        memset(&lspec, 0, sizeof(lspec));
        lspec.src_cap = leaf_ep;
        lspec.rights = CAP_R;
        lspec.badge = 0;
        strcpy(lspec.name, "_leaf.r");

        int lpid = proc_fork_cfg(0, 30, &lspec, 1);
        if(lpid == 0){
          ipc_close(sib_w);
          ipc_close(leaf_w);
          int leaf_r = ipc_cap_find("_leaf.r");
          if(leaf_r < 0 || ipc_cap_set_name(leaf_r, 0) != EIPC_OK)
            exit(2);

          struct ipc_msg lmsg;
          struct ipc_request_msg bad_req;
          struct ipc_reply_msg bad_rep, lrep;
          memset(&bad_req, 0, sizeof(bad_req));
          memset(&bad_rep, 0, sizeof(bad_rep));
          memset(&lrep, 0, sizeof(lrep));

          if(ipc_recv(leaf_r, &lmsg) == EIPC_OK && lmsg.type == IPC_MSG_REQUEST){
            struct topo_leaf_report lr;
            memset(&lr, 0, sizeof(lr));
            lr.leaf_tier = query_self_tier();
            lr.leaf_set_tier_rc = proc_set_tier(0, 35);
            lr.leaf_lower_rc = proc_fork_cfg(0, 20, 0, 0);

            bad_req.tag = 0xBAD1;
            lr.up_mid_rc = ipc_call(mid_self_w, &bad_req, &bad_rep);
            lr.up_cli_rc = ipc_call(up_w, &bad_req, &bad_rep);
            lr.up_notify_rc = ipc_notify(up_n, 0xA5ULL);

            ipc_grant_write(lmsg.req.rcvid, 0, 0, &lr, sizeof(lr));
            lrep.status = 0;
            lrep.data[0] = lmsg.req.data[0] + 30;
            ipc_reply(lmsg.req.rcvid, &lrep);
          }

          ipc_close(leaf_r);
          ipc_close(mid_self_w);
          ipc_close(up_w);
          ipc_close(up_n);
          exit(0);
        }

        ipc_close(leaf_ep);
        leaf_ep = -1;
        trep.leaf_pid = lpid;

        if(lpid > 0){
          struct ipc_grant lg;
          lg.va = (uint64)&trep.leaf;
          lg.len = sizeof(trep.leaf);
          lg.flags = IPC_GRANT_W;

          memset(&dreq, 0, sizeof(dreq));
          memset(&drep, 0, sizeof(drep));
          dreq.tag = 0x2030;
          dreq.data[0] = 7;
          int drc = ipc_call_grant(leaf_w, &dreq, &drep, &lg, 1);
          trep.down_rc = (drc == EIPC_OK && drep.status == 0 && drep.data[0] == 37)
                         ? EIPC_OK : (drc != EIPC_OK ? drc : -1);
          ipc_close(leaf_w);
          leaf_w = -1;

          int lst = -1;
          int wpid = wait(&lst);
          trep.leaf_wait_ok = (wpid == lpid && lst == 0) ? 1 : 0;
        } else {
          trep.down_rc = -1;
        }
      } else {
        trep.leaf_pid = -1;
        trep.down_rc = -1;
      }
      if(leaf_w >= 0)
        ipc_close(leaf_w);
      if(leaf_ep >= 0)
        ipc_close(leaf_ep);

      ipc_grant_write(mmsg.req.rcvid, 0, 0, &trep, sizeof(trep));
      mrep.status = 0;
      ipc_reply(mmsg.req.rcvid, &mrep);
    }

    for(int i = 0; i < 5; i++)
      ipc_close(mid_slots[i]);
    exit(0);
  }

  ipc_close(mid_ep);
  ipc_close(sib_ep);
  ipc_close(up_ep);

  if(sib_pid < 0 || mid_pid < 0){
    ipc_close(mid_cli);
    ipc_close(sib_pin);
    ipc_close(up_recv);
    if(sib_pid > 0){ kill(sib_pid); wait(0); }
    if(mid_pid > 0){ kill(mid_pid); wait(0); }
    printf("[ipcdemo] END case=topo ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }

  struct topo_mid_report trep;
  memset(&trep, 0, sizeof(trep));
  struct ipc_grant cg;
  cg.va = (uint64)&trep;
  cg.len = sizeof(trep);
  cg.flags = IPC_GRANT_W;

  struct ipc_request_msg creq;
  struct ipc_msg nmsg;
  struct ipc_reply_msg cresp;
  memset(&creq, 0, sizeof(creq));
  memset(&cresp, 0, sizeof(cresp));
  memset(&nmsg, 0, sizeof(nmsg));
  creq.tag = 1;
  int entry_rc = ipc_call_grant(mid_cli, &creq, &cresp, &cg, 1);
  int nrecv_rc = ipc_recv(up_recv, &nmsg);

  ipc_close(mid_cli);
  ipc_close(sib_pin);
  ipc_close(up_recv);

  int st[2] = { -1, -1 };
  wait(&st[0]);
  wait(&st[1]);

  printf("[ipcdemo] ACTOR case=topo role=client pid=%d tier=%d\n", getpid(), cli_tier);
  printf("[ipcdemo] ACTOR case=topo role=mid pid=%d tier=%d\n", mid_pid, trep.mid_tier);
  printf("[ipcdemo] ACTOR case=topo role=sib pid=%d tier=%d\n", sib_pid, sib_tier);
  printf("[ipcdemo] ACTOR case=topo role=leaf pid=%d tier=%d\n", trep.leaf_pid, trep.leaf.leaf_tier);

  int ok1 = (cli_tier == PROC_TIER_FREE &&
             svc_tier_rc == -1 &&
             entry_rc == EIPC_OK &&
             trep.mid_svc_tier_rc == -1);
  int ok2 = (cli_set_tier_rc == -1 &&
             entry_rc == EIPC_OK &&
             trep.mid_tier == 20 &&
             sib_tier == 20 &&
             trep.leaf.leaf_tier == 30 &&
             trep.mid_set_tier_rc == -1 &&
             trep.leaf.leaf_set_tier_rc == -1);
  int ok_mono = (entry_rc == EIPC_OK &&
                 trep.mid_lower_rc == -1 &&
                 trep.leaf.leaf_lower_rc == -1 &&
                 trep.leaf_pid > 0 &&
                 trep.leaf_wait_ok == 1);
  int ok3 = (entry_rc == EIPC_OK && cresp.status == 0 && trep.down_rc == EIPC_OK);
  int ok4 = (entry_rc == EIPC_OK &&
             trep.leaf.up_mid_rc == EIPC_TOPO &&
             trep.leaf.up_cli_rc == EIPC_TOPO &&
             trep.mid_up_cli_rc == EIPC_TOPO);
  int ok5 = (entry_rc == EIPC_OK &&
             trep.lat_rc == EIPC_TOPO &&
             trep.self_rc == EIPC_TOPO);
  int ok6 = (entry_rc == EIPC_OK &&
             trep.leaf.up_notify_rc == EIPC_OK &&
             nrecv_rc == EIPC_OK &&
             nmsg.type == IPC_MSG_NOTIFY &&
             nmsg.notify == 0xA5ULL);

  emit_check("topo", "svc_tier_deny", "proc_fork_cfg(0,100,0,0)", svc_tier_rc, -1, ok1,
             "svc_tier_100..255_init_only");
  printf("[ipcdemo] CHECK case=topo id=tier_write_once op=proc_set_tier(0,25) rc=%d expect=-1 ok=%d detail=syscall_mask_denied,tiers=%d/%d/%d\n",
         trep.mid_set_tier_rc, ok2 ? 1 : 0, cli_tier, trep.mid_tier, trep.leaf.leaf_tier);
  printf("[ipcdemo] CHECK case=topo id=tier_monotonic_deny op=proc_fork_cfg(20->15,30->20) rc=%d expect=-1 ok=%d detail=mid_15=%d,leaf_20=%d,elev_20->30=ok\n",
         trep.mid_lower_rc, ok_mono ? 1 : 0, trep.mid_lower_rc, trep.leaf.leaf_lower_rc);
  emit_check("topo", "down_call", "ipc_call(Mid:20->Leaf:30)", trep.down_rc, EIPC_OK, ok3,
             "EIPC_OK,strict_DAG_descent");
  printf("[ipcdemo] CHECK case=topo id=up_call_topo op=ipc_call(Leaf:30->Mid:20) rc=%d expect=%d ok=%d detail=EIPC_TOPO,to_cli=%d,mid_to_cli=%d\n",
         trep.leaf.up_mid_rc, EIPC_TOPO, ok4 ? 1 : 0, trep.leaf.up_cli_rc, trep.mid_up_cli_rc);
  printf("[ipcdemo] CHECK case=topo id=lateral_self_topo op=ipc_call(20->20) rc=%d expect=%d ok=%d detail=lateral=%d,self=%d\n",
         trep.lat_rc, EIPC_TOPO, ok5 ? 1 : 0, trep.lat_rc, trep.self_rc);
  printf("[ipcdemo] CHECK case=topo id=up_notify_cap_n op=ipc_notify(Leaf:30->Cli:0) rc=%d expect=%d ok=%d detail=bits=0x%lx\n",
         trep.leaf.up_notify_rc, EIPC_OK, ok6 ? 1 : 0, nmsg.notify);

  int all_ok = ok1 && ok2 && ok_mono && ok3 && ok4 && ok5 && ok6 &&
               st[0] == 0 && st[1] == 0;
  printf("[ipcdemo] END case=topo ok=%d ticks=%d\n", all_ok ? 1 : 0, uptime() - t0);
  return all_ok ? 0 : 1;
}

// =========================================================================
// Case 3: Call-scoped zero-copy memory grant isolation (ipc_call_grant)
// =========================================================================
static int
demo_grant(void)
{
  int t0 = uptime();
  printf("[ipcdemo] BEGIN case=grant\n");

  const char *ro_payload = "HN-XV6-GRANT-RO-DATA";
  const char *expected_reply = "REPLY:HN-XV6-GRANT-RO-DATA";
  memset(grant_ro_buf, 0, sizeof(grant_ro_buf));
  memset(grant_wo_buf, 0, sizeof(grant_wo_buf));
  strcpy(grant_ro_buf, ro_payload);

  int ep = ipc_ep_create();
  if(ep < 0){
    printf("[ipcdemo] END case=grant ok=0 ticks=0\n");
    return 1;
  }
  int cli_cap = ipc_cap_mint(ep, CAP_W, 0x6701);

  int rp[2];
  if(pipe(rp) < 0){
    ipc_close(cli_cap);
    ipc_close(ep);
    printf("[ipcdemo] END case=grant ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }

  struct cap_grant_spec spec = { ep, CAP_R, 0 };
  int srv_recv = -1;
  int srv_pid = fork_with_caps_tiered(&spec, 1, &srv_recv, PROC_TIER_FREE);
  if(srv_pid == 0){
    close(rp[0]);
    struct grant_srv_report r;
    memset(&r, 0, sizeof(r));
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));

    if(ipc_recv(srv_recv, &msg) == EIPC_OK &&
       msg.type == IPC_MSG_REQUEST && msg.req.rcvid != 0){
      r.grant0_len = (int)msg.req.grant_len[0];
      r.grant0_flags = (int)msg.req.grant_flags[0];
      r.grant1_len = (int)msg.req.grant_len[1];
      r.grant1_flags = (int)msg.req.grant_flags[1];

      memset(grant_srv_tmp, 0, sizeof(grant_srv_tmp));
      // Valid read from slot 0 (IPC_GRANT_R).
      r.read_ro_rc = ipc_grant_read(msg.req.rcvid, 0, grant_srv_tmp, 0, 64);

      // Attack 1: write into read-only grant slot 0.
      const char *evil = "PWNED";
      r.write_ro_rc = ipc_grant_write(msg.req.rcvid, 0, 0, evil, 5);

      // Attack 2: out-of-bounds read past granted window length (128 > 64).
      r.oob_rc = ipc_grant_read(msg.req.rcvid, 0, grant_srv_tmp, 0, 128);

      // Attack 3: read from write-only grant slot 1.
      r.read_wo_rc = ipc_grant_read(msg.req.rcvid, 1, grant_srv_tmp, 0, 64);

      // Valid write into write-only grant slot 1.
      char reply_buf[64];
      memset(reply_buf, 0, sizeof(reply_buf));
      strcpy(reply_buf, "REPLY:");
      memmove(reply_buf + 6, grant_srv_tmp, 20);
      r.write_wo_rc = ipc_grant_write(msg.req.rcvid, 1, 0, reply_buf, 64);

      uint64 spent_rcvid = msg.req.rcvid;
      rep.status = EIPC_OK;
      ipc_reply(spent_rcvid, &rep);

      // Attack 4: use-after-reply on revoked call-scoped grant.
      r.after_reply_rc = ipc_grant_read(spent_rcvid, 0, grant_srv_tmp, 0, 16);
    }

    write_all(rp[1], &r, sizeof(r));
    close(rp[1]);
    ipc_close(srv_recv);
    exit(0);
  }

  close(rp[1]);
  ipc_close(ep);
  if(srv_pid < 0){
    close(rp[0]);
    ipc_close(cli_cap);
    printf("[ipcdemo] END case=grant ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = 0x67;

  struct ipc_grant gs[2];
  gs[0].va = (uint64)grant_ro_buf;
  gs[0].len = 64;
  gs[0].flags = IPC_GRANT_R;
  gs[1].va = (uint64)grant_wo_buf;
  gs[1].len = 64;
  gs[1].flags = IPC_GRANT_W;

  int call_rc = ipc_call_grant(cli_cap, &req, &resp, gs, 2);

  struct grant_srv_report r;
  memset(&r, 0, sizeof(r));
  int got_rep = (read_all(rp[0], &r, sizeof(r)) == 0);
  close(rp[0]);
  ipc_close(cli_cap);

  int st = -1;
  wait(&st);

  int ro_intact = (strcmp(grant_ro_buf, ro_payload) == 0);
  int wo_match = (strcmp(grant_wo_buf, expected_reply) == 0);

  printf("[ipcdemo] ACTOR case=grant role=client pid=%d tier=0\n", getpid());
  printf("[ipcdemo] ACTOR case=grant role=server pid=%d tier=0\n", srv_pid);

  int ok1 = (got_rep && call_rc == EIPC_OK && r.read_ro_rc == EIPC_OK &&
             r.grant0_len == 64 && r.grant0_flags == IPC_GRANT_R);
  int ok2 = (got_rep && r.write_ro_rc == EIPC_PERM && ro_intact);
  int ok3 = (got_rep && r.oob_rc == EIPC_INVAL);
  int ok4 = (got_rep && r.read_wo_rc == EIPC_PERM);
  int ok5 = (got_rep && r.write_wo_rc == EIPC_OK && wo_match);
  int ok6 = (got_rep && r.after_reply_rc == EIPC_DEAD);

  emit_check("grant", "grant_read_ro", "ipc_grant_read(slot0:R,64B)", r.read_ro_rc, EIPC_OK, ok1,
             "EIPC_OK,caller_va_hidden");
  printf("[ipcdemo] CHECK case=grant id=grant_write_ro_deny op=ipc_grant_write(slot0:R) rc=%d expect=%d ok=%d detail=EIPC_PERM,ro_intact=%d\n",
         r.write_ro_rc, EIPC_PERM, ok2 ? 1 : 0, ro_intact);
  emit_check("grant", "grant_oob_deny", "ipc_grant_read(len=128>64)", r.oob_rc, EIPC_INVAL, ok3,
             "EIPC_INVAL,bounds_enforced");
  emit_check("grant", "grant_read_wo_deny", "ipc_grant_read(slot1:W)", r.read_wo_rc, EIPC_PERM, ok4,
             "EIPC_PERM,direction_enforced");
  printf("[ipcdemo] CHECK case=grant id=grant_write_wo_ok op=ipc_grant_write(slot1:W,64B) rc=%d expect=%d ok=%d detail=EIPC_OK,wo_match=%d\n",
         r.write_wo_rc, EIPC_OK, ok5 ? 1 : 0, wo_match);
  emit_check("grant", "grant_post_reply_revoke", "ipc_grant_read(after_reply)", r.after_reply_rc, EIPC_DEAD, ok6,
             "EIPC_DEAD,auto_revoked");

  int all_ok = ok1 && ok2 && ok3 && ok4 && ok5 && ok6 && st == 0;
  printf("[ipcdemo] END case=grant ok=%d ticks=%d\n", all_ok ? 1 : 0, uptime() - t0);
  return all_ok ? 0 : 1;
}

// =========================================================================
// Case 4: AsyncCall pipelining (IPC_MSG_ASYNC + more + ipc_areap) vs sync
//         serial + 1:1 crash EIPC_DEAD completion
// =========================================================================
static int
demo_async(void)
{
  int t0 = uptime();
  printf("[ipcdemo] BEGIN case=async\n");

  int srv_ep = ipc_ep_create();
  int rep_ep = ipc_ep_create();
  if(srv_ep < 0 || rep_ep < 0){
    if(srv_ep >= 0) ipc_close(srv_ep);
    if(rep_ep >= 0) ipc_close(rep_ep);
    printf("[ipcdemo] END case=async ok=0 ticks=0\n");
    return 1;
  }

  int srv_w = ipc_cap_mint(srv_ep, CAP_W, 0xA51C);
  int rep_r = ipc_cap_mint(rep_ep, CAP_R, 0);
  ipc_close(rep_ep);

  struct cap_grant_spec spec = { srv_ep, CAP_R, 0 };
  int srv_recv = -1;
  int srv_pid = fork_with_caps_tiered(&spec, 1, &srv_recv, PROC_TIER_FREE);
  if(srv_pid == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    uchar out[64];

    // Phase 1: handle DEMO_ASYNC_N sequential blocking sync requests.
    for(int i = 0; i < DEMO_ASYNC_N; i++){
      if(ipc_recv(srv_recv, &msg) != EIPC_OK || msg.type != IPC_MSG_REQUEST)
        exit(1);
      pause(1);
      memset(out, (uchar)(0x30 + i), sizeof(out));
      ipc_grant_write(msg.req.rcvid, 0, 0, out, sizeof(out));
      memset(&rep, 0, sizeof(rep));
      rep.status = EIPC_OK;
      rep.data[0] = msg.req.data[0] + 100;
      ipc_reply(msg.req.rcvid, &rep);
    }

    // Phase 2: receive ALL DEMO_ASYNC_N async requests BEFORE sending any reply
    // (proves zero head-of-line blocking), do one shared pause(1), reply in reverse!
    for(int i = 0; i < DEMO_ASYNC_N; i++){
      if(ipc_recv(srv_recv, &msg) != EIPC_OK || msg.type != IPC_MSG_REQUEST)
        exit(1);
      async_srv_reqs[i] = msg.req;
    }
    pause(1);
    for(int i = DEMO_ASYNC_N - 1; i >= 0; i--){
      int idx = (int)async_srv_reqs[i].data[0];
      memset(out, (uchar)(0x60 + idx), sizeof(out));
      ipc_grant_write(async_srv_reqs[i].rcvid, 0, 0, out, sizeof(out));
      memset(&rep, 0, sizeof(rep));
      rep.status = EIPC_OK;
      rep.data[0] = (uint64)(idx * 10 + 7);
      ipc_reply(async_srv_reqs[i].rcvid, &rep);
    }

    // Phase 3: hold 1 in-service async call while 2 remain queued, then exit.
    struct ipc_msg held;
    if(ipc_recv(srv_recv, &held) == EIPC_OK)
      pause(1);
    ipc_close(srv_recv);
    exit(0);
  }
  ipc_close(srv_ep);
  if(srv_pid < 0){
    ipc_close(rep_r);
    ipc_close(srv_w);
    printf("[ipcdemo] END case=async ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }

  printf("[ipcdemo] ACTOR case=async role=client pid=%d tier=0\n", getpid());
  printf("[ipcdemo] ACTOR case=async role=worker pid=%d tier=0\n", srv_pid);

  // --- Phase 1: Sync sequential ipc_call_grant ---
  printf("[ipcdemo] PHASE case=async name=sync_start\n");
  int ts0 = uptime();
  int sync_ok = 1;
  for(int i = 0; i < DEMO_ASYNC_N; i++){
    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    struct ipc_grant g;
    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    memset(async_sync_buf, 0, sizeof(async_sync_buf));
    req.tag = 1;
    req.data[0] = (uint64)i;
    g.va = (uint64)async_sync_buf;
    g.len = sizeof(async_sync_buf);
    g.flags = IPC_GRANT_W;
    if(ipc_call_grant(srv_w, &req, &resp, &g, 1) != EIPC_OK ||
       resp.data[0] != (uint64)(i + 100) ||
       async_sync_buf[0] != (uchar)(0x30 + i))
      sync_ok = 0;
  }
  int sync_ticks = uptime() - ts0;
  printf("[ipcdemo] PHASE case=async name=sync_end ticks=%d count=%d\n",
         sync_ticks, DEMO_ASYNC_N);

  // --- Phase 2: Pipelined AsyncCall (ipc_acall + IPC_MSG_ASYNC + ipc_areap) ---
  printf("[ipcdemo] PHASE case=async name=async_start\n");
  int ta0 = uptime();
  int submit_ok = 1;
  for(int i = 0; i < DEMO_ASYNC_N; i++){
    struct ipc_request_msg req;
    struct ipc_grant g;
    memset(&req, 0, sizeof(req));
    memset(async_out_buf[i], 0, sizeof(async_out_buf[i]));
    req.tag = 2;
    req.data[0] = (uint64)i;
    g.va = (uint64)async_out_buf[i];
    g.len = sizeof(async_out_buf[i]);
    g.flags = IPC_GRANT_W;
    if(ipc_acall(srv_w, rep_r, 0x1000ULL + (uint64)i, &req, &g, 1) != EIPC_OK)
      submit_ok = 0;
  }

  int seen[DEMO_ASYNC_N];
  int order[DEMO_ASYNC_N];
  memset(seen, 0, sizeof(seen));
  int reaped = 0;
  int async_data_ok = submit_ok;
  while(reaped < DEMO_ASYNC_N && submit_ok){
    struct ipc_msg ev;
    if(ipc_recv(rep_r, &ev) != EIPC_OK || ev.type != IPC_MSG_ASYNC){
      async_data_ok = 0;
      break;
    }
    struct ipc_async_done done[DEMO_ASYNC_N];
    done[0] = ev.async;
    int n = 1;
    if(ev.async.more > 0){
      int r = ipc_areap(rep_r, done + 1, DEMO_ASYNC_N - 1);
      if(r <= 0){
        async_data_ok = 0;
        break;
      }
      n += r;
    }
    for(int k = 0; k < n && reaped < DEMO_ASYNC_N; k++){
      int idx = (int)(done[k].cookie - 0x1000ULL);
      if(idx < 0 || idx >= DEMO_ASYNC_N || seen[idx] ||
         done[k].ipc_ret != EIPC_OK ||
         done[k].reply.data[0] != (uint64)(idx * 10 + 7) ||
         async_out_buf[idx][0] != (uchar)(0x60 + idx)){
        async_data_ok = 0;
      } else {
        seen[idx] = 1;
        order[reaped] = idx;
      }
      reaped++;
    }
  }
  int async_ticks = uptime() - ta0;

  char order_str[32];
  int opos = 0;
  for(int i = 0; i < reaped && opos < (int)sizeof(order_str) - 3; i++){
    if(i > 0)
      order_str[opos++] = ',';
    order_str[opos++] = (char)('0' + order[i]);
  }
  order_str[opos] = '\0';

  printf("[ipcdemo] PHASE case=async name=async_end ticks=%d count=%d peak=%d order=%s\n",
         async_ticks, DEMO_ASYNC_N, DEMO_ASYNC_N, order_str);

  // --- Phase 3: Worker crash 1:1 deterministic EIPC_DEAD completion ---
  int crash_submit_ok = 1;
  for(int i = 0; i < DEMO_CRASH_N; i++){
    struct ipc_request_msg req;
    memset(&req, 0, sizeof(req));
    req.tag = 3;
    if(ipc_acall(srv_w, rep_r, 0x2000ULL + (uint64)i, &req, 0, 0) != EIPC_OK)
      crash_submit_ok = 0;
  }

  int dead_cnt = 0;
  int creaped = 0;
  int last_dead_rc = 0;
  while(creaped < DEMO_CRASH_N && crash_submit_ok){
    struct ipc_msg ev;
    if(ipc_recv(rep_r, &ev) != EIPC_OK || ev.type != IPC_MSG_ASYNC)
      break;
    struct ipc_async_done done[DEMO_CRASH_N];
    done[0] = ev.async;
    int n = 1;
    if(ev.async.more > 0){
      int r = ipc_areap(rep_r, done + 1, DEMO_CRASH_N - 1);
      if(r <= 0)
        break;
      n += r;
    }
    for(int k = 0; k < n && creaped < DEMO_CRASH_N; k++){
      last_dead_rc = done[k].ipc_ret;
      if(done[k].ipc_ret == EIPC_DEAD)
        dead_cnt++;
      creaped++;
    }
  }

  ipc_close(rep_r);
  ipc_close(srv_w);
  int st = -1;
  wait(&st);

  int ooo_ok = (async_data_ok && reaped == DEMO_ASYNC_N &&
                strcmp(order_str, "5,4,3,2,1,0") == 0);
  int dead_ok = (crash_submit_ok && dead_cnt == DEMO_CRASH_N);

  printf("[ipcdemo] CHECK case=async id=sync_serial op=ipc_call(x%d,1t) rc=%d expect=0 ok=%d detail=ticks=%d\n",
         DEMO_ASYNC_N, sync_ok ? 0 : -1, sync_ok ? 1 : 0, sync_ticks);
  printf("[ipcdemo] CHECK case=async id=async_pipeline op=ipc_acall+areap(x%d) rc=%d expect=0 ok=%d detail=ticks=%d,peak=%d\n",
         DEMO_ASYNC_N, async_data_ok ? 0 : -1, async_data_ok ? 1 : 0, async_ticks, DEMO_ASYNC_N);
  printf("[ipcdemo] CHECK case=async id=async_ooo_grant op=cookie_ooo+grant_verify rc=%d expect=0 ok=%d detail=order=%s\n",
         ooo_ok ? 0 : -1, ooo_ok ? 1 : 0, order_str);
  printf("[ipcdemo] CHECK case=async id=async_crash_dead op=worker_exit(%d_inflight) rc=%d expect=%d ok=%d detail=reaped=%d/%d\n",
         DEMO_CRASH_N, last_dead_rc, EIPC_DEAD, dead_ok ? 1 : 0, dead_cnt, DEMO_CRASH_N);

  int all_ok = sync_ok && async_data_ok && ooo_ok && dead_ok && st == 0;
  printf("[ipcdemo] END case=async ok=%d ticks=%d\n", all_ok ? 1 : 0, uptime() - t0);
  return all_ok ? 0 : 1;
}

// =========================================================================
// Case 5: Direct Kernel IPC (ipc_call + ipc_reply_recv) vs VFS POSIX pipe
// =========================================================================
static int
demo_bench(void)
{
  int t0 = uptime();
  printf("[ipcdemo] BEGIN case=bench\n");

  // --- Part A: Direct kernel IPC (1 warmup + DEMO_BENCH_N measured rounds) ---
  int bench_ep = ipc_ep_create();
  if(bench_ep < 0){
    printf("[ipcdemo] END case=bench ok=0 ticks=0\n");
    return 1;
  }
  int cli_cap = ipc_cap_mint(bench_ep, CAP_W, 1);
  struct cap_grant_spec bspec = { bench_ep, CAP_R, 0 };
  int srv_recv = -1;
  int ipc_srv_pid = fork_with_caps_tiered(&bspec, 1, &srv_recv, PROC_TIER_FREE);
  if(ipc_srv_pid == 0){
    struct ipc_msg msg;
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));
    uint64 prev_rcvid = 0;
    for(int i = 0; i < DEMO_BENCH_N + 1; i++){
      if(ipc_reply_recv(srv_recv, prev_rcvid, prev_rcvid ? &rep : 0, &msg) != EIPC_OK ||
         msg.type != IPC_MSG_REQUEST)
        exit(1);
      rep.status = EIPC_OK;
      rep.data[0] = msg.req.data[0] + 1;
      prev_rcvid = msg.req.rcvid;
    }
    ipc_reply(prev_rcvid, &rep);
    ipc_close(srv_recv);
    exit(0);
  }
  ipc_close(bench_ep);
  if(ipc_srv_pid < 0){
    ipc_close(cli_cap);
    printf("[ipcdemo] END case=bench ok=0 ticks=%d\n", uptime() - t0);
    return 1;
  }

  // Warmup round so child is parked inside ipc_recv before timer starts.
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  int ipc_ok = (ipc_call(cli_cap, &req, &resp) == EIPC_OK);

  printf("[ipcdemo] PHASE case=bench name=ipc_start\n");
  int ti0 = uptime();
  for(int i = 0; i < DEMO_BENCH_N; i++){
    req.data[0] = (uint64)i;
    if(ipc_call(cli_cap, &req, &resp) != EIPC_OK || resp.data[0] != (uint64)(i + 1)){
      ipc_ok = 0;
      break;
    }
  }
  int ipc_ticks = uptime() - ti0;
  printf("[ipcdemo] PHASE case=bench name=ipc_end ticks=%d count=%d req=%d resp=%d\n",
         ipc_ticks, DEMO_BENCH_N, (int)sizeof(struct ipc_request_msg),
         (int)sizeof(struct ipc_reply_msg));
  ipc_close(cli_cap);
  int st_ipc = -1;
  wait(&st_ipc);

  // --- Part B: POSIX pipe over user-space vfsd (1 warmup + DEMO_BENCH_N) ---
  int p2c[2] = { -1, -1 }, c2p[2] = { -1, -1 };
  int pipe_ok = (pipe(p2c) == 0 && pipe(c2p) == 0);
  int pipe_pid = -1;
  int pipe_ticks = 0;
  int st_pipe = -1;

  if(!pipe_ok){
    if(p2c[0] >= 0) close(p2c[0]);
    if(p2c[1] >= 0) close(p2c[1]);
    if(c2p[0] >= 0) close(c2p[0]);
    if(c2p[1] >= 0) close(c2p[1]);
  } else {
    pipe_pid = fork();
    if(pipe_pid < 0){
      pipe_ok = 0;
      close(p2c[0]);
      close(p2c[1]);
      close(c2p[0]);
      close(c2p[1]);
    } else if(pipe_pid == 0){
      close(p2c[1]);
      close(c2p[0]);
      struct ipc_request_msg rbuf;
      struct ipc_reply_msg wbuf;
      memset(&wbuf, 0, sizeof(wbuf));
      for(int i = 0; i < DEMO_BENCH_N + 1; i++){
        if(read_all(p2c[0], &rbuf, sizeof(rbuf)) < 0)
          exit(1);
        wbuf.data[0] = rbuf.data[0] + 1;
        if(write_all(c2p[1], &wbuf, sizeof(wbuf)) < 0)
          exit(1);
      }
      close(p2c[0]);
      close(c2p[1]);
      exit(0);
    } else {
      close(p2c[0]);
      close(c2p[1]);

      struct ipc_request_msg wbuf;
      struct ipc_reply_msg rbuf;
      memset(&wbuf, 0, sizeof(wbuf));
      memset(&rbuf, 0, sizeof(rbuf));

      // Warmup round
      if(write_all(p2c[1], &wbuf, sizeof(wbuf)) < 0 ||
         read_all(c2p[0], &rbuf, sizeof(rbuf)) < 0)
        pipe_ok = 0;

      printf("[ipcdemo] PHASE case=bench name=pipe_start\n");
      int tp0 = uptime();
      for(int i = 0; pipe_ok && i < DEMO_BENCH_N; i++){
        wbuf.data[0] = (uint64)i;
        if(write_all(p2c[1], &wbuf, sizeof(wbuf)) < 0 ||
           read_all(c2p[0], &rbuf, sizeof(rbuf)) < 0 ||
           rbuf.data[0] != (uint64)(i + 1)){
          pipe_ok = 0;
          break;
        }
      }
      pipe_ticks = uptime() - tp0;
      printf("[ipcdemo] PHASE case=bench name=pipe_end ticks=%d count=%d req=%d resp=%d\n",
             pipe_ticks, DEMO_BENCH_N, (int)sizeof(struct ipc_request_msg),
             (int)sizeof(struct ipc_reply_msg));
      close(p2c[1]);
      close(c2p[0]);
      wait(&st_pipe);
    }
  }

  printf("[ipcdemo] ACTOR case=bench role=client pid=%d tier=0\n", getpid());
  printf("[ipcdemo] ACTOR case=bench role=ipc_srv pid=%d tier=0\n", ipc_srv_pid);
  printf("[ipcdemo] ACTOR case=bench role=pipe_peer pid=%d tier=0\n", pipe_pid);

  printf("[ipcdemo] CHECK case=bench id=ipc_direct_rt op=ipc_call+reply_recv(x%d) rc=%d expect=0 ok=%d detail=ticks=%d,bytes=%d/%d\n",
         DEMO_BENCH_N, ipc_ok ? 0 : -1, ipc_ok ? 1 : 0, ipc_ticks,
         (int)sizeof(struct ipc_request_msg), (int)sizeof(struct ipc_reply_msg));
  printf("[ipcdemo] CHECK case=bench id=pipe_vfs_rt op=vfs_pipe_rw(x%d) rc=%d expect=0 ok=%d detail=ticks=%d,bytes=%d/%d\n",
         DEMO_BENCH_N, pipe_ok ? 0 : -1, pipe_ok ? 1 : 0, pipe_ticks,
         (int)sizeof(struct ipc_request_msg), (int)sizeof(struct ipc_reply_msg));

  int all_ok = ipc_ok && pipe_ok && st_ipc == 0 && st_pipe == 0;
  printf("[ipcdemo] END case=bench ok=%d ticks=%d\n", all_ok ? 1 : 0, uptime() - t0);
  return all_ok ? 0 : 1;
}

int
main(int argc, char *argv[])
{
  const char *mode = (argc > 1) ? argv[1] : "all";
  int fail = 0;

  if(strcmp(mode, "all") == 0){
    fail |= demo_badge();
    fail |= demo_topo();
    fail |= demo_grant();
    fail |= demo_async();
    fail |= demo_bench();
  } else if(strcmp(mode, "badge") == 0){
    fail |= demo_badge();
  } else if(strcmp(mode, "topo") == 0){
    fail |= demo_topo();
  } else if(strcmp(mode, "grant") == 0){
    fail |= demo_grant();
  } else if(strcmp(mode, "async") == 0){
    fail |= demo_async();
  } else if(strcmp(mode, "bench") == 0){
    fail |= demo_bench();
  } else {
    printf("usage: ipcdemo [all|badge|topo|grant|async|bench]\n");
    exit(1);
  }

  printf("[ipcdemo] SUMMARY mode=%s ok=%d\n", mode, fail == 0 ? 1 : 0);
  exit(fail ? 1 : 0);
}
