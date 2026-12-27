// SPDX-License-Identifier: BSD-2-Clause
//
// ps: Query and display resident microkernel services (via srvlist() from init)
// and POSIX user processes (via proclist() from procd), merged by ascending PID
// (`ps` for all tasks, `ps -s` for services only).
//

#include "kernel/include/types.h"
#include "kernel/include/param.h"
#include "include/stat.h"
#include "abi/pm_abi.h"
#include "user/lib/user.h"

static struct pm_proc_info srv_infos[NPROC];
static struct pm_proc_info usr_infos[NPROC];

static const char *
state_label(uint16 st)
{
  switch(st){
  case PM_STATE_LIVE:
    return "live  ";
  case PM_STATE_WAIT:
    return "wait  ";
  case PM_STATE_EXITING:
    return "exit  ";
  case PM_STATE_ZOMBIE:
    return "zombie";
  default:
    return "???   ";
  }
}

// Negates via -(v + 1) + 1 to convert INT_MIN without signed overflow.
static void
print_padded_int(int v, int width)
{
  char buf[16];
  int n = 0;
  int neg = 0;
  uint uv;

  if(v < 0){
    neg = 1;
    uv = (uint)(-(v + 1)) + 1U;
  } else {
    uv = (uint)v;
  }
  do {
    buf[n++] = '0' + (uv % 10U);
    uv /= 10U;
  } while(uv > 0);
  if(neg)
    buf[n++] = '-';

  for(int i = n - 1; i >= 0; i--)
    write(1, &buf[i], 1);
  for(int pad = n; pad < width; pad++)
    write(1, " ", 1);
}

static void
print_entry(const struct pm_proc_info *info)
{
  int is_svc = (info->flags & PM_INFO_SVC) != 0;
  print_padded_int(info->pid, 6);
  print_padded_int(info->ppid, 6);
  printf("%s  ", is_svc ? "svc " : "user");
  print_padded_int(info->tier, 6);
  printf("%s  %s\n", state_label(info->state), info->name);
}

int
main(int argc, char *argv[])
{
  int svc_only = 0;

  if(argc == 2 && strcmp(argv[1], "-s") == 0){
    svc_only = 1;
  } else if(argc != 1){
    fprintf(2, "usage: ps [-s]\n");
    exit(1);
  }

  int ns = srvlist(srv_infos, NPROC);
  if(ns < 0){
    fprintf(2, "ps: srvlist failed\n");
    exit(1);
  }

  int nu = 0;
  if(!svc_only){
    nu = proclist(usr_infos, NPROC);
    if(nu < 0){
      fprintf(2, "ps: proclist failed\n");
      exit(1);
    }
  }

  printf("PID   PPID  ROLE  TIER  STATE   NAME\n");
  // Both srvlist() and proclist() return records sorted by ascending PID.
  int si = 0, ui = 0;
  while(si < ns || ui < nu){
    if(ui >= nu || (si < ns && srv_infos[si].pid <= usr_infos[ui].pid))
      print_entry(&srv_infos[si++]);
    else
      print_entry(&usr_infos[ui++]);
  }

  exit(0);
}
