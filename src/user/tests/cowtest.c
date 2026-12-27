//
// tests for copy-on-write fork() implementation.
//

#include "kernel/include/types.h"
#include "kernel/include/memlayout.h"
#include "user/lib/user.h"

#ifdef ARCH_LOONGARCH
#define PHYS_SIZE (PHYSTOP - RAMBASE)
#else
#define PHYS_SIZE (PHYSTOP - KERNBASE)
#endif

// allocate more than half of physical memory,
// then fork. this will fail in the default
// kernel, which does not support copy-on-write.
void
simpletest()
{
  uint64 phys_size = PHYS_SIZE;
  int sz = (phys_size / 3) * 2;

  printf("simple: ");

  char *p = sbrk(sz);
  if(p == (char*)0xffffffffffffffffL){
    printf("sbrk(%d) failed\n", sz);
    exit(-1);
  }

  for(char *q = p; q < p + sz; q += 4096){
    *(int*)q = getpid();
  }

  int pid = fork();
  if(pid < 0){
    printf("fork() failed\n");
    exit(-1);
  }

  if(pid == 0)
    exit(0);

  wait(0);

  if(sbrk(-sz) == (char*)0xffffffffffffffffL){
    printf("sbrk(-%d) failed\n", sz);
    exit(-1);
  }

  printf("ok\n");
}

// three processes all write COW memory.
// this causes more than half of physical memory
// to be allocated, so it also checks whether
// copied pages are freed.
void
threetest()
{
  uint64 phys_size = PHYS_SIZE;
  int sz = phys_size / 4;
  int pid1, pid2;

  printf("three: ");

  char *p = sbrk(sz);
  if(p == (char*)0xffffffffffffffffL){
    printf("sbrk(%d) failed\n", sz);
    exit(-1);
  }

  pid1 = fork();
  if(pid1 < 0){
    printf("fork failed\n");
    exit(-1);
  }
  if(pid1 == 0){
    pid2 = fork();
    if(pid2 < 0){
      printf("fork failed\n");
      exit(-1);
    }
    if(pid2 == 0){
      for(char *q = p; q < p + (sz/5)*4; q += 4096){
        *(int*)q = getpid();
      }
      for(char *q = p; q < p + (sz/5)*4; q += 4096){
        if(*(int*)q != getpid()){
          printf("wrong content\n");
          exit(-1);
        }
      }
      exit(-1);
    }
    for(char *q = p; q < p + (sz/2); q += 4096){
      *(int*)q = 9999;
    }
    exit(0);
  }

  for(char *q = p; q < p + sz; q += 4096){
    *(int*)q = getpid();
  }

  wait(0);

  pause(1);

  for(char *q = p; q < p + sz; q += 4096){
    if(*(int*)q != getpid()){
      printf("wrong content\n");
      exit(-1);
    }
  }

  if(sbrk(-sz) == (char*)0xffffffffffffffffL){
    printf("sbrk(-%d) failed\n", sz);
    exit(-1);
  }

  printf("ok\n");
}

// Keep fds and buf on separate pages so pipe copyout faults only on buf.
char junk1[4096];
int fds[2];
char junk2[4096];
char buf[4096];
char junk3[4096];

// test whether copyout() simulates COW faults.
void
filetest()
{
  enum { N = 4 };

  printf("file: ");

  buf[0] = 99;

  for(int i = 0; i < N; i++){
    if(pipe(fds) != 0){
      printf("pipe() failed\n");
      exit(-1);
    }
    int pid = fork();
    if(pid < 0){
      printf("fork failed\n");
      exit(-1);
    }
    if(pid == 0){
      pause(1);
      if(read(fds[0], buf, sizeof(i)) != sizeof(i)){
        printf("error: read failed\n");
        exit(1);
      }
      pause(1);
      int j = *(int*)buf;
      if(j != i){
        printf("error: read the wrong value %d; expected %d\n", j, i);
        exit(1);
      }
      exit(0);
    }
    if(write(fds[1], &i, sizeof(i)) != sizeof(i)){
      printf("error: write failed\n");
      exit(-1);
    }
  }

  int xstatus = 0;
  for(int i = 0; i < N; i++){
    wait(&xstatus);
    if(xstatus != 0){
      exit(1);
    }
  }

  if(buf[0] != 99){
    printf("error: child overwrote parent\n");
    exit(1);
  }

  printf("ok\n");
}

//
// try to expose races in page reference counting.
//
void
forkforktest()
{
  printf("forkfork: ");

  int sz = 256 * 4096;
  char *p = sbrk(sz);
  memset(p, 27, sz);

  int children = 3;

  for(int iter = 0; iter < 100; iter++){
    for(int nc = 0; nc < children; nc++){
      if(fork() == 0){
        pause(2);
        fork();
        fork();
        exit(0);
      }
    }

    for(int nc = 0; nc < children; nc++){
      int st;
      wait(&st);
    }
  }

  pause(5);
  for(int i = 0; i < sz; i += 4096){
    if(p[i] != 27){
      printf("error: parent's memory was modified!\n");
      exit(1);
    }
  }

  printf("ok\n");
}

static uint32 cow_bss_buf[1024] __attribute__((aligned(4096)));

// Multi-process SMP cross-hart COW regression test:
// Concurrent worker processes repeatedly populate writable TLB entries under
// their ASID, call fork() (serviced cross-process by procd's kfork_frozen),
// and immediately overwrite heap/BSS/stack buffers in the parent while the
// child verifies across CPUs that it never observes post-fork parent writes.
void
smpcowtest()
{
  enum { NWORKERS = 4, NITERS = 32, NPAGES = 16 };

  printf("smpcow: ");

  for(int w = 0; w < NWORKERS; w++){
    int wpid = fork();
    if(wpid < 0){
      printf("worker fork failed\n");
      exit(1);
    }
    if(wpid == 0){
      char *heap = sbrk(NPAGES * 4096);
      if(heap == (char *)0xffffffffffffffffL){
        printf("worker sbrk failed\n");
        exit(1);
      }
      volatile uint32 stack_canary[64];

      for(int iter = 0; iter < NITERS; iter++){
        uint32 pre_tag = 0x5a000000U | ((uint32)w << 16) | (uint32)iter;
        uint32 post_tag = 0xa5000000U | ((uint32)w << 16) | (uint32)iter;

        for(int pg = 0; pg < NPAGES; pg++){
          uint32 *p = (uint32 *)(heap + pg * 4096);
          p[0] = pre_tag ^ (uint32)pg;
          p[511] = pre_tag ^ (uint32)(pg + 0x100);
          p[1023] = pre_tag ^ (uint32)(pg + 0x200);
        }
        cow_bss_buf[0] = pre_tag ^ 0x700U;
        cow_bss_buf[1023] = pre_tag ^ 0x7ffU;
        for(int k = 0; k < 64; k++)
          stack_canary[k] = pre_tag ^ (uint32)(0x800 + k);

        int cpid = fork();
        if(cpid < 0){
          printf("iter fork failed\n");
          exit(1);
        }
        if(cpid == 0){
          for(int pass = 0; pass < 2; pass++){
            for(int pg = 0; pg < NPAGES; pg++){
              volatile uint32 *p = (volatile uint32 *)(heap + pg * 4096);
              if(p[0] != (pre_tag ^ (uint32)pg) ||
                 p[511] != (pre_tag ^ (uint32)(pg + 0x100)) ||
                 p[1023] != (pre_tag ^ (uint32)(pg + 0x200))){
                printf("error: child observed parent post-fork heap write (w=%d iter=%d pg=%d)\n",
                       w, iter, pg);
                exit(1);
              }
            }
            if(*(volatile uint32 *)&cow_bss_buf[0] != (pre_tag ^ 0x700U) ||
               *(volatile uint32 *)&cow_bss_buf[1023] != (pre_tag ^ 0x7ffU)){
              printf("error: child observed parent post-fork bss write (w=%d iter=%d)\n",
                     w, iter);
              exit(1);
            }
            for(int k = 0; k < 64; k++){
              if(stack_canary[k] != (pre_tag ^ (uint32)(0x800 + k))){
                printf("error: child observed parent post-fork stack write (w=%d iter=%d)\n",
                       w, iter);
                exit(1);
              }
            }
            for(volatile int spin = 0; spin < 20000; spin++)
              ;
          }
          for(int pg = 0; pg < NPAGES; pg += 2){
            uint32 *p = (uint32 *)(heap + pg * 4096);
            p[0] = 0x3c000000U ^ (uint32)pg;
          }
          cow_bss_buf[0] = 0x3c000700U;
          exit(0);
        }

        // Immediately mutate every COW page in parent before waiting on child.
        for(int pg = 0; pg < NPAGES; pg++){
          uint32 *p = (uint32 *)(heap + pg * 4096);
          p[0] = post_tag ^ (uint32)pg;
          p[511] = post_tag ^ (uint32)(pg + 0x100);
          p[1023] = post_tag ^ (uint32)(pg + 0x200);
        }
        cow_bss_buf[0] = post_tag ^ 0x700U;
        cow_bss_buf[1023] = post_tag ^ 0x7ffU;
        for(int k = 0; k < 64; k++)
          stack_canary[k] = post_tag ^ (uint32)(0x800 + k);

        int st = 0;
        if(wait(&st) != cpid || st != 0)
          exit(1);

        for(int pg = 0; pg < NPAGES; pg++){
          uint32 *p = (uint32 *)(heap + pg * 4096);
          if(p[0] != (post_tag ^ (uint32)pg) ||
             p[511] != (post_tag ^ (uint32)(pg + 0x100)) ||
             p[1023] != (post_tag ^ (uint32)(pg + 0x200))){
            printf("error: parent heap clobbered after child exit\n");
            exit(1);
          }
        }
        if(cow_bss_buf[0] != (post_tag ^ 0x700U) ||
           cow_bss_buf[1023] != (post_tag ^ 0x7ffU)){
          printf("error: parent bss clobbered after child exit\n");
          exit(1);
        }
      }

      if(sbrk(-NPAGES * 4096) == (char *)0xffffffffffffffffL){
        printf("worker shrink sbrk failed\n");
        exit(1);
      }
      exit(0);
    }
  }

  for(int w = 0; w < NWORKERS; w++){
    int st = 0;
    if(wait(&st) < 0 || st != 0){
      printf("error: smpcow worker failed (st=%d)\n", st);
      exit(1);
    }
  }

  printf("ok\n");
}

int
main(int argc, char *argv[])
{
  simpletest();

  // check that the first simpletest() freed the physical memory.
  simpletest();

  threetest();
  threetest();
  threetest();

  filetest();

  forkforktest();

  smpcowtest();

  printf("ALL COW TESTS PASSED\n");

  exit(0);
}
