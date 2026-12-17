// SPDX-License-Identifier: BSD-2-Clause
#include "kernel/types.h"
#include "include/stat.h"
#include "user/user.h"

static int
default_dev(const char *fstype)
{
  if(strcmp(fstype, "ext2") == 0)
    return 2;
  if(strcmp(fstype, "fat32") == 0)
    return 3;
  return 0;
}

int
main(int argc, char *argv[])
{
  int dev;

  if(argc < 2 || argc > 3){
    fprintf(2, "usage: fsck fstype [dev]\n");
    exit(1);
  }

  if(argc == 3)
    dev = atoi(argv[2]);
  else
    dev = default_dev(argv[1]);

  int repairs = fsck(argv[1], dev);
  if(repairs < 0){
    fprintf(2, "fsck: failed\n");
    exit(1);
  }

  printf("fsck: %s dev %d clean (%d repaired)\n", argv[1], dev, repairs);
  exit(0);
}
