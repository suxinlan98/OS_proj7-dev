// Repro #10: consoled swallows EIPC_DEAD from uartd.
// After crash-looping uartd (>5 rapid exits) so init permanently closes SVC_UART:
//   (A) write(1, ...) silently drops output and returns fake full byte count (12).
//   (B) read(0, ...) hangs forever in vfsd (WAIT_CONSOLE_READ) instead of returning -1.
// Results are persisted to /repro10.out because uartd is permanently dead.

#include "kernel/types.h"
#include "kernel/ipc.h"
#include "include/fcntl.h"
#include "user/user.h"

static void
log_fd(int fd, const char *s)
{
  write(fd, s, strlen(s));
}

int
main(void)
{
  printf("[repro_10] crash-looping uartd to permanently close SVC_UART...\n");

  // Rapidly kill uartd 6 times inside SVC_RAPID_WINDOW_TICKS (50 ticks).
  int kills = 0;
  int last_pid = -1;
  for(int t = 0; t < 80 && kills < 7; t++){
    int p = findpid("uartd");
    if(p > 0 && p != last_pid){
      kill(p);
      last_pid = p;
      kills++;
    }
    pause(1);
  }

  // Wait until uartd stays absent for 15 consecutive ticks (SVC_UART closed).
  int absent = 0;
  for(int t = 0; t < 80 && absent < 15; t++){
    if(findpid("uartd") <= 0)
      absent++;
    else
      absent = 0;
    pause(1);
  }

  int fd = open("/repro10.out", O_CREATE | O_WRONLY | O_TRUNC);
  if(fd < 0)
    exit(2);

  if(findpid("uartd") > 0){
    log_fd(fd, "[repro_10] SETUP_ERROR: uartd still alive\n");
    close(fd);
    exit(2);
  }

  // (A) write(1, ...) while uartd is permanently dead.
  int wrc = write(1, "DROPPED_DATA", 12);
  if(wrc == 12){
    log_fd(fd, "[repro_10] BUG_REPRODUCED_WRITE: write(1) returned fake success (12) while uartd permanently dead!\n");
  } else {
    log_fd(fd, "[repro_10] WRITE_FAILED_HONESTLY\n");
  }

  // (B) read(0, ...) while uartd is permanently dead.
  int done_ep = ipc_ep_create();
  int done_w = ipc_cap_mint(done_ep, CAP_W, 0);
  int done_r = ipc_cap_mint(done_ep, CAP_R, 0);
  ipc_close(done_ep);

  int rdr = fork();
  if(rdr == 0){
    ipc_close(done_r);
    char buf[16];
    int rrc = read(0, buf, sizeof(buf));
    ipc_notify(done_w, (rrc < 0) ? 1ULL : 2ULL);
    exit(0);
  }
  int wd = fork();
  if(wd == 0){
    ipc_close(done_r);
    pause(15);
    ipc_notify(done_w, 4ULL);
    exit(0);
  }
  ipc_close(done_w);

  struct ipc_request_msg m;
  memset(&m, 0, sizeof(m));
  ipc_recv(done_r, &m);
  if(m.notify & 4ULL){
    log_fd(fd, "[repro_10] BUG_REPRODUCED_READ: read(0) hung permanently in vfsd while uartd permanently dead!\n");
    kill(rdr);
  } else {
    log_fd(fd, "[repro_10] READ_FAILED_HONESTLY\n");
    kill(wd);
  }
  wait(0);
  wait(0);
  ipc_close(done_r);
  log_fd(fd, "[repro_10] REPORT_COMPLETE\n");
  close(fd);
  exit(0);
}
