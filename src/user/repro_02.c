// Repro #02: ep->gen does not advance when ep->recv_refs drops to 0.
// Under supervisor CAP_GRANT_R/W retention (ep->refcnt >= 1), worker's
// ipc_close(srv1) drops recv_refs 1->0, sets detach_ext=1, snapshots ep_gen,
// and releases ep->lock. Parent spins on ipc_notify(sup, 1) to detect the exact
// moment ep->recv_refs hits 0, immediately mints srv2 (CAP_R) and re-binds
// IRQ_TIMER on the same endpoint (whose ep->gen did NOT advance!). Worker's
// delayed irq_unbind_ep(ep, ep_gen) then matches the unchanged ep->gen and
// destroys parent's brand-new live IRQ route!

#include "kernel/types.h"
#include "kernel/ipc.h"
#include "kernel/irq.h"
#include "user/user.h"

int
main(void)
{
  int raw = ipc_ep_create();
  int sup = ipc_cap_mint(raw, CAP_W | CAP_GRANT_R | CAP_GRANT_W, 0);
  int worker_gr = ipc_cap_mint(raw, CAP_GRANT_R, 0);
  ipc_close(raw);

  int sync_ep = ipc_ep_create();
  int sync_w = ipc_cap_mint(sync_ep, CAP_W, 0);
  int sync_r = ipc_cap_mint(sync_ep, CAP_R, 0);
  ipc_close(sync_ep);

  int done_ep = ipc_ep_create();
  int done_w = ipc_cap_mint(done_ep, CAP_W, 0);
  int done_r = ipc_cap_mint(done_ep, CAP_R, 0);
  ipc_close(done_ep);

  int pid = fork();
  if(pid == 0){
    ipc_close(sup);
    ipc_close(sync_r);
    ipc_close(done_r);

    struct ipc_request_msg m;
    memset(&m, 0, sizeof(m));
    for(int iter = 0; iter < 5000; iter++){
      int srv1 = ipc_cap_mint(worker_gr, CAP_R, 0);
      if(srv1 < 0 || irq_bind(IRQ_TIMER, srv1, 1ULL) != EIPC_OK)
        exit(2);
      m.tag = (uint64)iter;
      if(ipc_send(sync_w, &m) != EIPC_OK)
        break;
      // Short pause on some iterations so parent is already spinning on ipc_notify().
      if((iter & 3) == 0)
        for(volatile int k = 0; k < 200; k++) ;
      ipc_close(srv1);
      if(ipc_send(done_w, &m) != EIPC_OK)
        break;
    }
    exit(0);
  }

  ipc_close(worker_gr);
  ipc_close(sync_w);
  ipc_close(done_w);

  struct ipc_request_msg m;
  for(int iter = 0; iter < 5000; iter++){
    if(ipc_recv(sync_r, &m) != EIPC_OK)
      break;
    // Spin until worker's ipc_close(srv1) has dropped ep->recv_refs to 0
    // and released ep->lock (while worker is racing toward irq_unbind_ep).
    while(ipc_notify(sup, 1ULL) != EIPC_DEAD)
      ;
    int srv2 = ipc_cap_mint(sup, CAP_R, 0);
    if(srv2 < 0){
      printf("[repro_02] mint srv2 failed\n");
      kill(pid);
      exit(2);
    }
    // Race worker's irq_unbind_ep(ep, stale_gen): unbind old route if still active,
    // then bind brand-new route on live srv2.
    irq_unbind(IRQ_TIMER, srv2);
    int bound = (irq_bind(IRQ_TIMER, srv2, 2ULL) == EIPC_OK);
    // Wait until worker's ipc_close(srv1) -> irq_unbind_ep(ep, ep_gen) has returned.
    if(ipc_recv(done_r, &m) != EIPC_OK)
      break;
    if(bound){
      int rc = irq_unbind(IRQ_TIMER, srv2);
      if(rc != EIPC_OK){
        printf("[repro_02] BUG_REPRODUCED at iter %d: live srv2 IRQ route vanished (irq_unbind=%d) due to unchanged ep->gen ABA!\n",
               iter, rc);
        ipc_close(srv2);
        kill(pid);
        wait(0);
        exit(1);
      }
    }
    ipc_close(srv2);
  }

  kill(pid);
  wait(0);
  printf("[repro_02] NO_ABA_OBSERVED\n");
  exit(0);
}
