// Repro #11: Ordinary unprivileged user process triggers kernel panic("init exiting")!
// When sh exits under user-process slot pressure (NPROC_USER=64), init's main()
// breaks out of wait() and calls fork(); on fork() < 0, init calls exit(1),
// panicking the kernel instead of retrying / reaping zombies.

#include "kernel/types.h"
#include "user/user.h"

int
main(void)
{
  int sh_pid = findpid("sh");
  printf("[repro_11] filling NPROC_USER slots and killing sh (pid %d)...\n", sh_pid);

  // Fill all remaining user process slots; each child also keeps trying fork()
  // briefly so the single slot freed when init reaps sh is immediately taken.
  int spawned = 0;
  for(int i = 0; i < 64; i++){
    int p = fork();
    if(p < 0)
      break;
    if(p == 0){
      for(int j = 0; j < 200; j++){
        int g = fork();
        if(g == 0){
          pause(30);
          exit(0);
        }
      }
      pause(30);
      exit(0);
    }
    spawned++;
  }
  printf("[repro_11] spawned %d children; killing sh now\n", spawned);
  if(sh_pid > 0)
    kill(sh_pid);

  // Also try to claim sh's freed slot right as init reaps sh.
  for(int j = 0; j < 500; j++){
    int g = fork();
    if(g == 0){
      pause(30);
      exit(0);
    }
  }
  pause(30);
  exit(0);
}
