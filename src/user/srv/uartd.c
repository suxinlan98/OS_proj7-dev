// SPDX-License-Identifier: BSD-2-Clause
//
// Standalone user-space 16550A UART hardware driver (uartd).
// Owns MMIO registers via dev_map() and UART0_IRQ via irq_bind(), providing
// raw byte-stream TX/RX and async RX notifications to consoled.
//

#include "kernel/include/types.h"
#include "kernel/include/ipc.h"
#include "kernel/include/devdrv.h"
#include "abi/uart_abi.h"
#include "abi/console_abi.h"
#include "user/lib/user.h"
#include "user/lib/ipc_loop.h"

#define RHR             0
#define THR             0
#define IER             1
#define IER_RX_ENABLE   (1 << 0)
#define IER_TX_ENABLE   (1 << 1)
#define ISR             2
#define LSR             5
#define LSR_RX_READY    (1 << 0)
#define LSR_TX_IDLE     (1 << 5)

// TX_LOW_WM adds hysteresis before re-notifying consoled after UART_AGAIN.
#define UART_IRQ_NOTIFY_BIT (1ULL << 1)
#define RX_BUF_SZ           1024
#define TX_BUF_SZ           4096
#define TX_LOW_WM           (TX_BUF_SZ / 2)

static volatile uchar *uart_regs;
static int uart_irq;
static int recv_cap;
static int console_notify_cap;

// Unsigned wrap-around ring indices (used bytes == w - r).
static uchar rx_buf[RX_BUF_SZ];
static uint rx_r;
static uint rx_w;

static uchar tx_buf[TX_BUF_SZ];
static uint tx_r;
static uint tx_w;
// Armed on UART_AGAIN so consoled is notified once TX drains to TX_LOW_WM.
static int tx_notify_armed;

static inline uchar
reg_read(int r)
{
  return uart_regs[r];
}

static inline void
reg_write(int r, uchar v)
{
  uart_regs[r] = v;
}

static int
drain_hw_rx(void)
{
  int got = 0;
  while(reg_read(LSR) & LSR_RX_READY){
    uchar c = reg_read(RHR);
    if(rx_w - rx_r < RX_BUF_SZ){
      rx_buf[rx_w++ % RX_BUF_SZ] = c;
      got = 1;
    }
  }
  return got;
}

// Enable THRE IRQ only while tx_buf is non-empty to prevent IRQ storms.
static void
update_tx_ier(void)
{
  uchar ier = IER_RX_ENABLE;
  if(tx_r != tx_w)
    ier |= IER_TX_ENABLE;
  reg_write(IER, ier);
}

static void
pump_hw_tx(void)
{
  while(tx_r != tx_w && (reg_read(LSR) & LSR_TX_IDLE)){
    reg_write(THR, tx_buf[tx_r++ % TX_BUF_SZ]);
  }
  update_tx_ier();
}

static struct ipc_loop srv_loop;

// Clear ISR, drain RX, pump TX, ACK kernel IRQ, and notify consoled.
static void
service_uart_hw(int ack_irq)
{
  (void)reg_read(ISR);
  int got_rx = drain_hw_rx();
  pump_hw_tx();

  if(ack_irq){
    io_fence();
    irq_ack(uart_irq, recv_cap);
    io_fence();
    // Re-check LSR after ACK so edge-triggered LS7A UART never drops edges.
    if(drain_hw_rx())
      got_rx = 1;
    pump_hw_tx();
  }

  uint64 notify_bits = 0;
  if(got_rx || rx_r != rx_w)
    notify_bits |= CONSOLE_NOTIFY_UART_RX;
  if(tx_notify_armed && (TX_BUF_SZ - (tx_w - tx_r)) >= TX_LOW_WM){
    tx_notify_armed = 0;
    notify_bits |= CONSOLE_NOTIFY_UART_TX;
  }
  if(notify_bits != 0 && console_notify_cap >= 0)
    ipc_notify(console_notify_cap, notify_bits);
}

// Returns UART_AGAIN (arming TX low-watermark notify) when tx_buf is full.
static void
handle_write(const struct ipc_request_msg *req)
{
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));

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

  pump_hw_tx();
  if((tx_w - tx_r) >= TX_BUF_SZ){
    tx_notify_armed = 1;
    rep.status = UART_AGAIN;
    ipc_loop_reply(&srv_loop, req->rcvid, &rep);
    return;
  }

  uchar stage[128];
  uint32 copied = 0;
  while(copied < n && (tx_w - tx_r) < TX_BUF_SZ){
    uint32 space = TX_BUF_SZ - (tx_w - tx_r);
    uint32 rem = n - copied;
    uint32 chunk = rem < space ? rem : space;
    if(chunk > sizeof(stage))
      chunk = sizeof(stage);

    if(ipc_grant_read(req->rcvid, 0, stage, copied, chunk) != EIPC_OK){
      pump_hw_tx();
      if(tx_notify_armed && (TX_BUF_SZ - (tx_w - tx_r)) >= TX_LOW_WM &&
         console_notify_cap >= 0){
        tx_notify_armed = 0;
        ipc_notify(console_notify_cap, CONSOLE_NOTIFY_UART_TX);
      }
      rep.status = (copied > 0) ? (int)copied : -1;
      ipc_loop_reply(&srv_loop, req->rcvid, &rep);
      return;
    }

    for(uint32 i = 0; i < chunk; i++)
      tx_buf[tx_w++ % TX_BUF_SZ] = stage[i];
    copied += chunk;
    pump_hw_tx();
  }

  if(tx_notify_armed && (TX_BUF_SZ - (tx_w - tx_r)) >= TX_LOW_WM &&
     console_notify_cap >= 0){
    tx_notify_armed = 0;
    ipc_notify(console_notify_cap, CONSOLE_NOTIFY_UART_TX);
  }

  rep.status = (int)copied;
  ipc_loop_reply(&srv_loop, req->rcvid, &rep);
}

static void
handle_read_poll(const struct ipc_request_msg *req)
{
  struct ipc_reply_msg rep;
  memset(&rep, 0, sizeof(rep));

  // Opportunistically poll hardware FIFO as well.
  drain_hw_rx();

  uint32 max_len = req->grant_len[0];
  if(max_len > 0x7fffffffU){
    rep.status = -1;
    ipc_loop_reply(&srv_loop, req->rcvid, &rep);
    return;
  }
  if(max_len == 0 || rx_r == rx_w){
    rep.status = 0;
    ipc_loop_reply(&srv_loop, req->rcvid, &rep);
    return;
  }
  if((req->grant_flags[0] & IPC_GRANT_W) == 0){
    rep.status = -1;
    ipc_loop_reply(&srv_loop, req->rcvid, &rep);
    return;
  }

  uchar stage[128];
  uint32 total = 0;
  while(total < max_len && rx_r != rx_w){
    uint32 avail = rx_w - rx_r;
    uint32 chunk = max_len - total;
    if(chunk > avail)
      chunk = avail;
    if(chunk > sizeof(stage))
      chunk = sizeof(stage);

    for(uint32 i = 0; i < chunk; i++)
      stage[i] = rx_buf[(rx_r + i) % RX_BUF_SZ];

    if(ipc_grant_write(req->rcvid, 0, total, stage, chunk) != EIPC_OK){
      rep.status = (total > 0) ? (int)total : -1;
      ipc_loop_reply(&srv_loop, req->rcvid, &rep);
      return;
    }
    rx_r += chunk;
    total += chunk;
  }

  rep.status = (int)total;
  ipc_loop_reply(&srv_loop, req->rcvid, &rep);
}

// Map UART0 MMIO, verify isolation, clear stale state, and bind/enable IRQ.
static int
init_uart_hw(void)
{
  struct dev_info info;
  if(devinfo(DEV_ID_UART0, &info) < 0)
    return -1;
  if(info.bus_type != DEV_BUS_MMIO ||
     (info.region_mask & (1U << DEV_REGION_MMIO0)) == 0)
    return -1;

  // Verify cross-device isolation and non-PCI dev_ctl rejection.
  if(dev_map(DEV_ID_BLK0, DEV_REGION_MMIO0, 0) != MAP_FAILED)
    return -1;
  if(dev_ctl(DEV_ID_UART0, DEV_CTL_SET_BUS_MASTER, 0) >= 0)
    return -1;

  uint64 sz = 0;
  uint64 va = dev_map(DEV_ID_UART0, DEV_REGION_MMIO0, &sz);
  if(va == MAP_FAILED || sz < 8)
    return -1;
  // Exercise sub-page offset unmap + remap (e.g. LoongArch UART0 +0x1e0).
  if(dev_unmap(va) < 0)
    return -1;
  sz = 0;
  va = dev_map(DEV_ID_UART0, DEV_REGION_MMIO0, &sz);
  if(va == MAP_FAILED || sz < 8)
    return -1;

  uart_regs = (volatile uchar *)va;
  uart_irq = info.irq;

  // Preserve 38.4K 8N1 + FIFO set by early_uart_init() without touching LCR/FCR (TRAP-14).
  reg_write(IER, 0x00);
  while(reg_read(LSR) & LSR_RX_READY)
    (void)reg_read(RHR);
  (void)reg_read(ISR);

  if(irq_bind(uart_irq, recv_cap, UART_IRQ_NOTIFY_BIT) != EIPC_OK)
    return -1;
  if(irq_enable(uart_irq, recv_cap) != EIPC_OK)
    return -1;

  reg_write(IER, IER_RX_ENABLE);
  io_fence();
  drain_hw_rx();
  if(rx_r != rx_w && console_notify_cap >= 0)
    ipc_notify(console_notify_cap, CONSOLE_NOTIFY_UART_RX);
  return 0;
}

int
main(void)
{
  recv_cap = ipc_cap_find(CAP_NAME_SELF);
  console_notify_cap = ipc_cap_find(CAP_NAME_CONSOLED);
  if(recv_cap < 0 || console_notify_cap < 0)
    exit(1);

  if(init_uart_hw() < 0)
    exit(1);

  ipc_loop_init(&srv_loop, recv_cap);
  struct ipc_msg msg;
  while(ipc_loop_next(&srv_loop, &msg) == EIPC_OK){
    if(msg.type == IPC_MSG_NOTIFY){
      if(msg.notify & UART_IRQ_NOTIFY_BIT)
        service_uart_hw(1);
      continue;
    }
    if(msg.type != IPC_MSG_REQUEST)
      continue;

    if(msg.req.tag == UART_OP_PING){
      if(msg.req.rcvid != 0){
        struct ipc_reply_msg rep;
        memset(&rep, 0, sizeof(rep));
        rep.status = 0;
        ipc_loop_reply(&srv_loop, msg.req.rcvid, &rep);
      }
    } else if(msg.req.tag == UART_OP_WRITE){
      if(msg.req.rcvid != 0)
        handle_write(&msg.req);
    } else if(msg.req.tag == UART_OP_READ_POLL){
      if(msg.req.rcvid != 0)
        handle_read_poll(&msg.req);
    } else if(msg.req.rcvid != 0){
      struct ipc_reply_msg rep;
      memset(&rep, 0, sizeof(rep));
      rep.status = EIPC_INVAL;
      ipc_loop_reply(&srv_loop, msg.req.rcvid, &rep);
    }
  }

  exit(0);
}
