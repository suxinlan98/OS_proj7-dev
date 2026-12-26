#ifndef _KERNEL_PARAM_H_
#define _KERNEL_PARAM_H_

// Process, CPU, and user execution limits
#define NPROC_SVC      12                  // reserved process slots for init & core services
#define NPROC_USER     64                  // maximum number of ordinary user processes
#define NPROC          (NPROC_SVC + NPROC_USER) // total process table slots
#define NCPU            8                  // maximum number of CPUs
#define USERSTACK       2                  // user stack pages (8 KiB)
#define PROC_TIER_FREE      0              // untiered process (init & ordinary user apps)
#define PROC_TIER_USER_MAX 99              // max topology tier assignable by non-init processes
#define PROC_TIER_SVC_MIN 100              // min topology tier reserved for init-supervised services
#define PROC_TIER_MAX     255              // maximum process dependency topology tier

// fork_frozen() creation flags
#define FORK_CLEAN_CAPS (1 << 0)           // start child with empty IPC capability table

// Microkernel IPC, IRQ, and device-mapping limits
#define NOIPC               16             // max IPC capabilities per process
#define NCAPNAME            32             // max IPC capability name length (including NUL)
#define NIPC_EP_MAX         (NPROC * NOIPC) // max active IPC endpoints system-wide
#define NIPC_EP_STATIC      32             // static boot/OOM reserve IPC endpoints (chunk 0)
#define NIPC_EP_SVC_RSV     8              // static endpoints reserved for init/services under OOM
#define NIPC_ASYNC_PER_PROC 20             // max concurrent AsyncCall slots per process
#define NIPC_ASYNC_MAX      (NPROC * NIPC_ASYNC_PER_PROC) // max system-wide AsyncCall slots
#define NIPC_ASYNC_STATIC   16             // static boot/OOM reserve AsyncCall slots (chunk 0)
#define NIPC_ASYNC_SVC_RSV  8              // static AsyncCall slots reserved for init/services under OOM
#define NIRQ                64             // system-wide IRQ routing table slots
#define NDEVMAP         8                  // max concurrent user-space MMIO mappings per process
#define NPMEM           8                  // max concurrent pinned physical memory mappings per process
#define PMEM_MAX_PAGES 64                  // max total pinned physical pages per process (256 KiB)

#endif // _KERNEL_PARAM_H_
