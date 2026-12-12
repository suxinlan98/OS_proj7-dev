// Repro #07: kexec() does not cancel pending BLOCKED_REPLY callers.
// A server receives an ipc_call_grant() and calls exec() without replying:
// the caller stays stuck in BLOCKED_REPLY across exec(), and the newly exec'd
// image can still read/write the caller's granted buffer and reply via rcvid!

#include "kernel/types.h"
#include "kernel/ipc.h"
#include "user/user.h"

static void
u64_to_hex(uint64 v, char *buf)
{
  const char *hex = "0123456789abcdef";
  for(int i = 0; i < 16; i++)
    buf[15 - i] = hex[(v >> (i * 4)) & 0xf];
  buf[16] = '\0';
}

static uint64
hex_to_u64(const char *s)
{
  uint64 v = 0;
  for(int i = 0; s[i]; i++){
    char c = s[i];
    uint64 d = 0;
    if(c >= '0' && c <= '9') d = (uint64)(c - '0');
    else if(c >= 'a' && c <= 'f') d = (uint64)(c - 'a' + 10);
    else if(c >= 'A' && c <= 'F') d = (uint64)(c - 'A' + 10);
    v = (v << 4) | d;
  }
  return v;
}

int
main(int argc, char *argv[])
{
  // Post-exec mode: attempt to steal/overwrite pre-exec caller's memory grant!
  if(argc >= 3 && strcmp(argv[1], "--post-exec") == 0){
    uint64 rcvid = hex_to_u64(argv[2]);
    char stolen[32];
    memset(stolen, 0, sizeof(stolen));
    int rrc = ipc_grant_read(rcvid, 0, stolen, 0, 18);
    int wrc = ipc_grant_write(rcvid, 0, 0, "HIJACKED_POST_EXEC", 18);
    struct ipc_reply_msg rep;
    memset(&rep, 0, sizeof(rep));
    rep.status = 777;
    int rprc = ipc_reply(rcvid, &rep);
    if(rrc == EIPC_OK || wrc == EIPC_OK || rprc == EIPC_OK){
      printf("[repro_07] BUG_REPRODUCED: post-exec binary accessed pre-exec grant (read=%d '%s', write=%d, reply=%d)!\n",
             rrc, stolen, wrc, rprc);
    }
    exit(0);
  }

  int ep = ipc_ep_create();
  int cli = ipc_cap_mint(ep, CAP_W, 0);
  int srv = ipc_cap_mint(ep, CAP_R, 0);
  ipc_close(ep);

  int pid = fork();
  if(pid == 0){
    ipc_close(cli);
    struct ipc_request_msg m;
    memset(&m, 0, sizeof(m));
    if(ipc_recv(srv, &m) != EIPC_OK)
      exit(2);
    ipc_close(srv);
    char hexid[20];
    u64_to_hex(m.rcvid, hexid);
    char *av[] = { "repro_07", "--post-exec", hexid, 0 };
    exec("/repro_07", av);
    exit(3);
  }
  ipc_close(srv);

  char buf[32];
  memset(buf, 0, sizeof(buf));
  memmove(buf, "SECRET_CALLER_DATA", 18);
  struct ipc_grant g = { .va = (uint64)buf, .len = 32, .flags = IPC_GRANT_ALL };
  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = 1;

  int rc = ipc_call_grant(cli, &req, &resp, &g, 1);
  wait(0);
  ipc_close(cli);

  if(rc != EIPC_DEAD){
    printf("[repro_07] BUG_REPRODUCED: caller expected EIPC_DEAD across server exec(), got rc=%d status=%d buf='%s'!\n",
           rc, resp.status, buf);
    exit(1);
  }
  printf("[repro_07] KEXEC_CANCELLED_OK\n");
  exit(0);
}
