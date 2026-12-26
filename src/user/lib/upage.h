// SPDX-License-Identifier: BSD-2-Clause
//
// Per-process 4 KiB user-space page arena backed by sbrk(+/-).
//
// Allows multiple independent dynamic structures in the same single-threaded
// user-space daemon (e.g., req_queue, upool vfiles, upool pipes, dynamic pipe
// buffers) to share one linear process break without stranding interior freed
// pages:
//   - Free pages sit on a process-wide intrusive singly linked list sorted by
//     ascending virtual address.
//   - upage_alloc() reuses the lowest-address free page first (so top-of-break
//     pages drain fastest), or aligns and calls sbrk(4096) when empty.
//   - upage_free() inserts the page in address order and immediately coalesces
//     all contiguous free pages sitting at sbrk(0) in a single negative sbrk()
//     call, returning 100% of dynamic physical pages to the kernel once burst
//     load drains regardless of alloc/free interleaving.
//

#ifndef _USER_UPAGE_H_
#define _USER_UPAGE_H_

#include "kernel/include/types.h"

#ifndef SBRK_ERROR
#include "user/lib/user.h"
#endif

#define UPAGE_SIZE 4096U

struct upage_node {
  struct upage_node *next;
};

_Static_assert(UPAGE_SIZE >= sizeof(struct upage_node),
               "UPAGE_SIZE must fit intrusive upage_node");

// Weak global merged by the linker into a single per-process free-page list
// across all translation units in the binary.
struct upage_node *__upage_free_list __attribute__((weak));

static inline void *
upage_alloc(void)
{
  if(__upage_free_list != 0){
    struct upage_node *n = __upage_free_list;
    __upage_free_list = n->next;
    memset(n, 0, UPAGE_SIZE);
    return (void *)n;
  }

  char *brk = sbrk(0);
  if(brk == SBRK_ERROR)
    return 0;

  uint pad = (uint)((UPAGE_SIZE - ((uint64)brk & (UPAGE_SIZE - 1U))) & (UPAGE_SIZE - 1U));
  if(pad > 0 && sbrk((int)pad) == SBRK_ERROR)
    return 0;

  char *page = sbrk((int)UPAGE_SIZE);
  if(page == SBRK_ERROR){
    if(pad > 0)
      (void)sbrk(-(int)pad);
    return 0;
  }
  return (void *)page;
}

static inline void
upage_free(void *page)
{
  if(page == 0)
    return;
  if(((uint64)page & (UPAGE_SIZE - 1U)) != 0)
    exit(1);

  struct upage_node *node = (struct upage_node *)page;
  struct upage_node **pp = &__upage_free_list;
  while(*pp != 0 && (uint64)(*pp) < (uint64)node)
    pp = &(*pp)->next;
  if(*pp == node)
    exit(1);
  node->next = *pp;
  *pp = node;

  char *brk = sbrk(0);
  if(brk == SBRK_ERROR || __upage_free_list == 0)
    return;

  struct upage_node **cut_pp = 0;
  uint run_pages = 0;
  for(struct upage_node **cur_pp = &__upage_free_list; *cur_pp != 0; cur_pp = &(*cur_pp)->next){
    struct upage_node *cur = *cur_pp;
    if(cut_pp == 0){
      cut_pp = cur_pp;
      run_pages = 1U;
    }
    if(cur->next != 0){
      if((char *)cur + UPAGE_SIZE != (char *)cur->next){
        cut_pp = 0;
        run_pages = 0;
      } else {
        run_pages++;
      }
    } else if((char *)cur + UPAGE_SIZE != brk){
      cut_pp = 0;
      run_pages = 0;
    }
  }

  if(cut_pp != 0 && run_pages > 0 && run_pages <= (0x40000000U / UPAGE_SIZE)){
    struct upage_node *detached = *cut_pp;
    *cut_pp = 0;
    if(sbrk(-(int)(run_pages * UPAGE_SIZE)) == SBRK_ERROR)
      *cut_pp = detached;
  }
}

#endif // _USER_UPAGE_H_
