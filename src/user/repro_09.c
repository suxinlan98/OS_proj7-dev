// Repro #09: Permanent pipe deadlock in vfsd when writing > 2 * PIPESIZE (1024B)
// with >= 2 parked readers. handle_write() unrolls only 2 passes, draining the
// pipe completely and parking the writer at off=1024 in WAIT_PIPE_WRITE on an
// empty buffer; subsequent handle_read() parks in WAIT_PIPE_READ without calling
// pump_pipe(), permanently deadlocking both writer and reader.

#include "kernel/types.h"
#include "kernel/ipc.h"
#include "user/user.h"

static char wbuf[1025];
static char rbuf[512];

int
main(void)
{
  int p[2];
  if(pipe(p) < 0){
    printf("[repro_09] pipe() failed\n");
    exit(2);
  }
  memset(wbuf, 'A', sizeof(wbuf));

  int done_ep = ipc_ep_create();
  int done_w = ipc_cap_mint(done_ep, CAP_W, 0);
  int done_r = ipc_cap_mint(done_ep, CAP_R, 0);
  ipc_close(done_ep);

  // Fork 2 readers that park in WAIT_PIPE_READ (512B each).
  int r1 = fork();
  if(r1 == 0){
    close(p[1]);
    ipc_close(done_r);
    ipc_close(done_w);
    read(p[0], rbuf, 512);
    exit(0);
  }
  int r2 = fork();
  if(r2 == 0){
    close(p[1]);
    ipc_close(done_r);
    ipc_close(done_w);
    read(p[0], rbuf, 512);
    exit(0);
  }

  // Give r1 and r2 time to park in WAIT_PIPE_READ.
  pause(3);

  // Fork writer writing 1025 bytes (> 2 * PIPESIZE).
  int w = fork();
  if(w == 0){
    close(p[0]);
    ipc_close(done_r);
    int nw = write(p[1], wbuf, 1025);
    if(nw == 1025)
      ipc_notify(done_w, 1ULL);
    close(p[1]);
    exit(0);
  }

  // r1 and r2 complete immediately (draining all 1024 bytes), leaving w parked
  // at off=1024 on an empty pipe!
  wait(0);
  wait(0);

  // Now fork r3 to read the final 1 byte — it parks in WAIT_PIPE_READ without pumping w!
  int r3 = fork();
  if(r3 == 0){
    close(p[1]);
    ipc_close(done_r);
    int nr = read(p[0], rbuf, 512);
    if(nr == 1)
      ipc_notify(done_w, 2ULL);
    close(p[0]);
    exit(0);
  }

  close(p[0]);
  close(p[1]);

  // Watchdog timer child: fire after 20 ticks if w and r3 remain deadlocked.
  int wd = fork();
  if(wd == 0){
    ipc_close(done_r);
    pause(20);
    ipc_notify(done_w, 4ULL);
    exit(0);
  }
  ipc_close(done_w);

  uint64 seen = 0;
  struct ipc_request_msg m;
  while((seen & 3ULL) != 3ULL){
    if(ipc_recv(done_r, &m) != EIPC_OK)
      break;
    seen |= m.notify;
    if(seen & 4ULL){
      printf("[repro_09] BUG_REPRODUCED: writer (pid %d) and reader3 (pid %d) permanently deadlocked on empty pipe (seen=0x%lx)!\n",
             w, r3, seen);
      kill(w);
      kill(r3);
      wait(0);
      wait(0);
      wait(0);
      ipc_close(done_r);
      exit(1);
    }
  }

  kill(wd);
  wait(0);
  wait(0);
  wait(0);
  ipc_close(done_r);
  printf("[repro_09] PIPE_COMPLETED_OK\n");
  exit(0);
}
