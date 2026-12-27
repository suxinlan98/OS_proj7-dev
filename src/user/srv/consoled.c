// SPDX-License-Identifier: BSD-2-Clause
//
// Standalone user-space console line-discipline service (consoled).
// Sits strictly between vfsd (top-down AsyncCall CONSOLE_OP_READ /
// CONSOLE_OP_WRITE) and uartd (raw 16550A byte stream + CAP_N data-plane
// readiness notifications), implementing canonical line editing
// (\b, Ctrl-U, Ctrl-D EOF, \r->\n, echo) with zero reverse capability to vfsd.
//

#include "kernel/include/types.h"
#include "kernel/include/ipc.h"
#include "abi/uart_abi.h"
#include "abi/console_abi.h"
#include "user/lib/user.h"
#include "user/lib/ipc_loop.h"

#define C(x)           ((x) - '@')
#define INPUT_BUF_SIZE 512

static int recv_cap;
static int uart_cap;

// Canonical ring: [r, w) committed lines, [w, e) line being edited.
static char console_buf[INPUT_BUF_SIZE];
static uint console_r;
static uint console_w;
static uint console_e;

// Single-slot deferred waiters (at most one active vfsd reader/writer).
static int    rx_pending;
static uint64 rx_rcvid;
static uint32 rx_target;

static int    tx_pending;
static uint64 tx_rcvid;
static uint32 tx_total;
static uint32 tx_stage_len;
static char   tx_stage[1024];

static struct ipc_loop srv_loop;

static void pull_uart_rx(void);

static int
uart_send_bytes(const char *buf, int n)
{
  if(n <= 0)
    return 0;

  struct ipc_request_msg req;
  struct ipc_reply_msg resp;
  struct ipc_grant grant;

  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  req.tag = UART_OP_WRITE;
  grant.va = (uint64)buf;
  grant.len = (uint32)n;
  grant.flags = IPC_GRANT_R;

  int rc = ipc_call_grant(uart_cap, &req, &resp, &grant, 1);
  if(rc != EIPC_OK)
    return -1;
  if(resp.status == UART_AGAIN)
    return UART_AGAIN;
  if(resp.status < 0 || resp.status > n)
    return -1;
  return resp.status;
}

static void
echo_backspace(void)
{
  (void)uart_send_bytes("\b \b", 3);
}

static void
echo_char(char c)
{
  (void)uart_send_bytes(&c, 1);
}

static void
process_rx_char(uchar raw)
{
  int c = (int)raw;
  switch(c){
  case C('U'):
    while(console_e != console_w &&
          console_buf[(console_e - 1) % INPUT_BUF_SIZE] != '\n'){
      console_e--;
      echo_backspace();
    }
    break;
  case C('H'):
  case '\x7f':
    if(console_e != console_w){
      console_e--;
      echo_backspace();
    }
    break;
  default:
    if(c != 0 && (console_e - console_r) < INPUT_BUF_SIZE){
      c = (c == '\r') ? '\n' : c;
      echo_char((char)c);
      console_buf[console_e++ % INPUT_BUF_SIZE] = (char)c;
      if(c == '\n' || c == C('D') || (console_e - console_r) == INPUT_BUF_SIZE)
        console_w = console_e;
    }
    break;
  }
}

// Flush immediately so deferred vfsd AsyncCalls wake promptly.
static void
reply_immediate(uint64 rcvid, int status)
{
  if(rcvid == 0)
    return;
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));
  rep.status = status;
  ipc_loop_reply(&srv_loop, rcvid, &rep);
  ipc_loop_flush(&srv_loop);
}

// ---- Deferred RX/TX completion & backpressure ----

static void
complete_pending_rx(void)
{
  if(!rx_pending || console_r == console_w)
    return;

  uint64 rcvid = rx_rcvid;
  uint32 target = rx_target;
  rx_pending = 0;
  rx_rcvid = 0;
  rx_target = 0;

  // Zero-byte grant probe verifies caller liveness before consuming console_buf.
  char stage[128];
  int probe = ipc_grant_write(rcvid, 0, 0, stage, 0);
  if(probe == EIPC_DEAD)
    return;
  if(probe != EIPC_OK){
    reply_immediate(rcvid, -1);
    return;
  }

  uint cur_r = console_r;
  uint32 copied = 0;
  uint32 slen = 0;

  while(copied + slen < target && cur_r != console_w){
    uint rpos = cur_r++;
    char c = console_buf[rpos % INPUT_BUF_SIZE];

    if(c == C('D')){
      if(copied + slen > 0){
        // Leave Ctrl-D for the next read() so caller observes a 0-byte EOF next.
        cur_r--;
      }
      break;
    }

    stage[slen++] = c;
    if(slen == sizeof(stage) || c == '\n'){
      int grc = ipc_grant_write(rcvid, 0, copied, stage, slen);
      if(grc != EIPC_OK){
        if(grc != EIPC_DEAD)
          reply_immediate(rcvid, -1);
        return;
      }
      copied += slen;
      slen = 0;
      if(c == '\n')
        break;
    }
  }

  if(slen > 0){
    int grc = ipc_grant_write(rcvid, 0, copied, stage, slen);
    if(grc != EIPC_OK){
      if(grc != EIPC_DEAD)
        reply_immediate(rcvid, -1);
      return;
    }
    copied += slen;
  }

  int was_full = ((console_e - console_r) >= INPUT_BUF_SIZE);
  uint32 raw_consumed = cur_r - console_r;
  console_r = cur_r;
  reply_immediate(rcvid, (int)copied);

  // If the line ring was full, freeing space lets uartd resume draining RX.
  if(was_full && raw_consumed > 0)
    pull_uart_rx();
}

static void
pull_uart_rx(void)
{
  uchar raw[128];

  for(;;){
    // Apply backpressure when the 512-byte line buffer is full instead of
    // draining uartd and silently discarding overflow bytes.
    uint used = console_e - console_r;
    if(used >= INPUT_BUF_SIZE)
      break;
    uint32 ask = INPUT_BUF_SIZE - used;
    if(ask > sizeof(raw))
      ask = sizeof(raw);

    struct ipc_request_msg req;
    struct ipc_reply_msg resp;
    struct ipc_grant grant;

    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.tag = UART_OP_READ_POLL;
    grant.va = (uint64)raw;
    grant.len = ask;
    grant.flags = IPC_GRANT_W;

    int rc = ipc_call_grant(uart_cap, &req, &resp, &grant, 1);
    if(rc != EIPC_OK || resp.status <= 0 || (uint32)resp.status > ask)
      break;

    int got = resp.status;
    for(int i = 0; i < got; i++)
      process_rx_char(raw[i]);
    if(got < (int)ask)
      break;
  }

  if(rx_pending && console_r != console_w)
    complete_pending_rx();
}

// Drops dead callers silently; retries staged chunk until done or UART_AGAIN.
static void
pump_pending_tx(void)
{
  if(!tx_pending)
    return;

  if(ipc_grant_read(tx_rcvid, 0, tx_stage, 0, 0) == EIPC_DEAD){
    tx_pending = 0;
    tx_rcvid = 0;
    tx_total = 0;
    tx_stage_len = 0;
    return;
  }

  int sent = uart_send_bytes(tx_stage, (int)tx_stage_len);
  if(sent == UART_AGAIN)
    return;

  uint64 rcvid = tx_rcvid;
  uint32 n = tx_total;
  uint32 first_chunk = tx_stage_len;
  tx_pending = 0;
  tx_rcvid = 0;
  tx_total = 0;
  tx_stage_len = 0;

  if(sent < 0){
    reply_immediate(rcvid, -1);
    return;
  }

  uint32 off = (uint32)sent;
  if((uint32)sent == first_chunk){
    while(off < n){
      uint32 chunk = n - off;
      if(chunk > sizeof(tx_stage))
        chunk = sizeof(tx_stage);
      if(ipc_grant_read(rcvid, 0, tx_stage, off, chunk) != EIPC_OK)
        break;
      sent = uart_send_bytes(tx_stage, (int)chunk);
      if(sent == UART_AGAIN || sent < 0)
        break;
      off += (uint32)sent;
      if((uint32)sent < chunk)
        break;
    }
  }

  reply_immediate(rcvid, (int)off);
}

// Aborts parked write on UART_DOWN so vfsd does not hang; reads stay intact.
static void
fail_pending_tx(void)
{
  if(!tx_pending)
    return;
  uint64 rcvid = tx_rcvid;
  tx_pending = 0;
  tx_rcvid = 0;
  tx_total = 0;
  tx_stage_len = 0;
  reply_immediate(rcvid, -1);
}

// Parks only when UART_AGAIN occurs before any bytes were accepted (off == 0).
static void
handle_write(const struct ipc_request_msg *req)
{
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));

  if(tx_pending){
    if(ipc_grant_read(tx_rcvid, 0, tx_stage, 0, 0) == EIPC_DEAD){
      tx_pending = 0;
      tx_rcvid = 0;
      tx_total = 0;
      tx_stage_len = 0;
    } else {
      rep.status = EIPC_BUSY;
      ipc_loop_reply(&srv_loop, req->rcvid, &rep);
      return;
    }
  }

  uint32 n = req->grant_len[0];
  if(n == 0){
    rep.status = 0;
    ipc_loop_reply(&srv_loop, req->rcvid, &rep);
    return;
  }
  if(n > 0x7fffffffU || (req->grant_flags[0] & IPC_GRANT_R) == 0){
    rep.status = -1;
    ipc_loop_reply(&srv_loop, req->rcvid, &rep);
    return;
  }

  uint32 off = 0;
  while(off < n){
    uint32 chunk = n - off;
    if(chunk > sizeof(tx_stage))
      chunk = sizeof(tx_stage);
    if(ipc_grant_read(req->rcvid, 0, tx_stage, off, chunk) != EIPC_OK){
      rep.status = (off > 0) ? (int)off : -1;
      ipc_loop_reply(&srv_loop, req->rcvid, &rep);
      return;
    }
    int sent = uart_send_bytes(tx_stage, (int)chunk);
    if(sent == UART_AGAIN){
      if(off == 0){
        tx_pending = 1;
        tx_rcvid = req->rcvid;
        tx_total = n;
        tx_stage_len = chunk;
        return;
      }
      rep.status = (int)off;
      ipc_loop_reply(&srv_loop, req->rcvid, &rep);
      return;
    }
    if(sent < 0){
      rep.status = (off > 0) ? (int)off : -1;
      ipc_loop_reply(&srv_loop, req->rcvid, &rep);
      return;
    }
    off += (uint32)sent;
    if((uint32)sent < chunk)
      break;
  }

  rep.status = (int)off;
  ipc_loop_reply(&srv_loop, req->rcvid, &rep);
}

static void
handle_read(const struct ipc_request_msg *req)
{
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));

  if(rx_pending){
    if(ipc_grant_write(rx_rcvid, 0, 0, console_buf, 0) == EIPC_DEAD){
      rx_pending = 0;
      rx_rcvid = 0;
      rx_target = 0;
    } else {
      rep.status = EIPC_BUSY;
      ipc_loop_reply(&srv_loop, req->rcvid, &rep);
      return;
    }
  }

  uint32 target = req->grant_len[0];
  if(target == 0){
    rep.status = 0;
    ipc_loop_reply(&srv_loop, req->rcvid, &rep);
    return;
  }
  if(target > 0x7fffffffU || (req->grant_flags[0] & IPC_GRANT_W) == 0){
    rep.status = -1;
    ipc_loop_reply(&srv_loop, req->rcvid, &rep);
    return;
  }

  // Never synchronously call pull_uart_rx() here when console_r == console_w:
  // parking without touching uartd keeps blocked read(0) completely immune to
  // transient uartd crashes and restarts while consoled stays alive.
  rx_pending = 1;
  rx_rcvid = req->rcvid;
  rx_target = target;
  if(console_r != console_w)
    complete_pending_rx();
}

int
main(void)
{
  recv_cap = ipc_cap_find(CAP_NAME_SELF);
  uart_cap = ipc_cap_find(CAP_NAME_UARTD);
  if(recv_cap < 0 || uart_cap < 0)
    exit(1);

  ipc_loop_init(&srv_loop, recv_cap);
  pull_uart_rx();

  struct ipc_msg msg;
  while(ipc_loop_next(&srv_loop, &msg) == EIPC_OK){
    if(msg.type == IPC_MSG_NOTIFY){
      // On UART_RESTART, re-pull RX and retry any parked TX against the new uartd.
      if(msg.notify & CONSOLE_NOTIFY_UART_DOWN)
        fail_pending_tx();
      if(msg.notify & (CONSOLE_NOTIFY_UART_RX | CONSOLE_NOTIFY_UART_RESTART))
        pull_uart_rx();
      if(msg.notify & (CONSOLE_NOTIFY_UART_TX | CONSOLE_NOTIFY_UART_RESTART))
        pump_pending_tx();
      continue;
    }
    if(msg.type != IPC_MSG_REQUEST)
      continue;

    if(msg.req.tag == CONSOLE_OP_PING){
      if(msg.req.rcvid != 0){
        struct ipc_reply_msg rep;
        memset(&rep, 0, sizeof(rep));
        rep.status = 0;
        ipc_loop_reply(&srv_loop, msg.req.rcvid, &rep);
        ipc_loop_flush(&srv_loop);
      }
      pull_uart_rx();
    } else if(msg.req.tag == CONSOLE_OP_WRITE){
      if(msg.req.rcvid != 0)
        handle_write(&msg.req);
    } else if(msg.req.tag == CONSOLE_OP_READ){
      if(msg.req.rcvid != 0)
        handle_read(&msg.req);
    } else if(msg.req.rcvid != 0){
      struct ipc_reply_msg rep;
      memset(&rep, 0, sizeof(rep));
      rep.status = EIPC_INVAL;
      ipc_loop_reply(&srv_loop, msg.req.rcvid, &rep);
    }
  }

  exit(0);
}
