---
name: xv6-ipc-boundary
description: "Architecture-independent IPC ABI, capability boundary, and service crash-recovery contracts for an xv6 microkernel. Use when designing or modifying kernel IPC transport, service lifecycle hooks, user-space service protocols, or crash recovery policy. Do not use for RISC-V/LoongArch hardware register, PTE, or IRQ-controller quirks, or single-backend filesystem logic."
---

# xv6 IPC & Service Boundary

Keep IPC transport clean, decoupled, and fault-isolated while enforcing strict separation between kernel mechanism and user-space service policy.

## 1. Mechanism vs. Policy & Low Coupling

- **Kernel owns mechanics**: scheduling, VM/protection (including COW and unified `CREATED`/`EXEC_WIP` VM load primitives), traps, monotonic tick counter & single-deadline notification (`timer.c` / `SYS_timer_ctl`), per-process syscall/IRQ/device privilege gating (`struct proc_priv` via pre-start `proc_set_priv`), generic IPC transport and endpoint/capability/grant authorization, cold/caller-cloned pre-start task creation (`proc_create` / `fork_frozen(rcvid)`), per-supervisor non-blocking task exit notification (`p->supervisor->dead_head` + `pm_bind` / `proc_reap`), IRQ routing, device MMIO mapping, single-image root supervisor (`init`, PID 1) bootstrap, and emergency polling output (`early_uart_putc`).
- **User services own policy and state**: non-blocking event-driven supervisor (`init`, reaping cold-spawned services directly via `proc_reap()` and `/sh` + user orphans via `procd`'s `INIT_NOTIFY_CHILD_EXIT` doorbell + `wait_nohang()`, serving the read-only service directory `CAP_NAME_SRVD` / `findsrvpid` / `srvlist`, async `SVC_PROBING` PINGs, and multiplexed `timerd` deadlines), embedded service CPIO archive and cold service ELF loading (`init`), POSIX user process management (`procd`, zero service state: user process tree, `fork`/`proc_fork_cfg`, `wait`/`wait_nohang`, `kill`, `proclist`, streaming ELF64 loader), timer multiplexing (`timerd`, leaf tier 135: dynamic OOM-safe min-heap servicing `pause()` and `TIMER_OP_SLEEP`), dynamic 4 KiB page-pooled FD tables & pipes (`vfsd` via `upage`/`upool`), UART/console, filesystem, and slice-badged block policy/state (`BLK_SLICE_BADGE`) live in user space—zero FS, FD, block, console, CPIO parser, `sleep(&ticks)` 76-proc scan, or upward lifecycle-hook RPCs in the kernel.
- **Explicit, orthogonal interfaces**: Cross-boundary communication uses fixed-width message headers, separate request/reply structs without field overloading, and capability-checked endpoints; avoid hidden global state, kernel proxy layers, or cross-layer callbacks. Keep kernel-delivered event tags orthogonal: `IPC_TAG_ASYNC` signals completed `ipc_acall` items ready for batched `ipc_areap()` (with `ep->async_pending` level-triggered re-arm on partial reap), while `IPC_TAG_NOTIFY` carries all 64 bits (`0..63`) exclusively for `CAP_N`, IRQ, `pm_bind`, and `timer_ctl` notifications. Servers temporarily draining in-flight barriers (such as `fs_server`'s 1-slot `barrier_req`) may pass `IPC_RECV_EVENTS_ONLY` to `ipc_recv_flags` / `ipc_reply_recv_flags` so only `IPC_TAG_ASYNC` / `IPC_TAG_NOTIFY` events wake the receiver while incoming requests stay FIFO-queued in kernel `ep->sendq`.
- **IPC-EP-only capabilities**: Capabilities (`ipc_cap` / `CAP_*`) strictly represent communication rights to an IPC endpoint (`CAP_R`, `CAP_W`, `CAP_N`, `CAP_GRANT_R`, `CAP_GRANT_W`, and unforgeable `badge`). Never overload `ipc_cap` with generic kernel object types (e.g., task, VSpace, IRQ, or device capabilities); keep non-IPC kernel authority orthogonal in `struct proc_priv` (`syscall_mask` + `irq_mask` + `dev_mask`, delegated write-once pre-start via `proc_set_priv` with global exclusivity masks) and bind async event delivery to ordinary endpoints via `CAP_R`.
- **Control-plane port liveness**: Supervisors and brokers retain pure control-plane `CAP_GRANT_R | CAP_GRANT_W` (no permanent `CAP_R` or data-plane `CAP_W`/`CAP_N`). Endpoints track uniform per-right reference counts `cap_refs[NCAP_RIGHTS]`, and receiver no-producer `EIPC_DEAD` fires only when `!ep_has_potential_producers_locked(ep)` (`cap_refs[CAP_BIT_W] == 0 && cap_refs[CAP_BIT_N] == 0 && cap_refs[CAP_BIT_GRANT_W] == 0 && ksources_refs == 0`), keeping resident service ports open across zero-client windows while preserving immediate EOF once all senders/notifiers and `CAP_GRANT_W` authorities close (whereas `do_ipc_send()` still fails fast with `EIPC_DEAD` whenever `ep->receiver == 0`, even if `cap_refs[CAP_BIT_GRANT_R] > 0`).

## 2. Wire ABI & OOM Progress

- **Pointer-free, fixed-width ABI**: Never pass kernel pointers, locks, or internal kernel structs across the boundary; lock wire layouts with `_Static_assert`.
- **Allocation-free hot path, dynamic 4 KiB page-chunked `kpool` & OOM reserves**: Synchronous IPC send/receive/reply, capability mint/grant/close, and crash-cleanup paths must make progress under zero free pages without calling `kalloc()`. Kernel `endpoints` (`NIPC_EP_MAX = NPROC * NOIPC`) and `async_pool` (`NIPC_ASYNC_MAX = NPROC * NIPC_ASYNC_PER_PROC`, 11-bit `rcvid` slot index + 52-bit generation) scale on demand in 4 KiB `kalloc()` page chunks via `struct kpool` (`src/kernel/mm/kpool.c`) outside all spinlocks, automatically unlinking and `kfree()`ing empty dynamic chunks (`c >= 1`) outside all spinlocks when `used_mask == 0` (with `ep->has_caps` + `ep->mem_pins` lifetime pinning and `async_lock`-guarded `kpool_get_locked` lookup to prevent SMP use-after-free). Static chunk `0` (`NIPC_EP_STATIC = 32`, `NIPC_ASYNC_STATIC = 16`) reserves its tail slots (`NIPC_EP_SVC_RSV = 8`, `NIPC_ASYNC_SVC_RSV = 8`) exclusively for root/service tasks (`pid == 1 || topo_tier >= PROC_TIER_SVC_MIN`) when `kalloc()` fails, and `bcache` falls back cleanly to synchronous RPC when `ipc_acall` returns `EIPC_BUSY` with zero inflight I/O.
- **Service resource reservations**: Reserve dedicated process slots (`NPROC_SVC`) and static IPC OOM slots for core services and the supervisor so user-space fork/memory bombs cannot starve recovery.

## 3. Concurrency & Wait Interruptibility

- **Cross-address-space transfer safety**: Never hold a spinlock across user-memory copies or RPCs. Pin active cross-address-space grants (`in_use` refcount) until completion before reusing or freeing their slots.
- **Downward-only lifecycle coordination**: Process lifecycle (`VFS_OP_PM_FORK`, `VFS_OP_PM_EXIT`) and ELF streaming (`VFS_OP_PM_EXEC_*`) flow strictly downward from `procd` (tier 105) to `vfsd` (tier 110) over non-blocking `ipc_acall` / `ipc_areap` authenticated via `VFS_BADGE_PM`; the kernel never issues upward synchronous RPCs (`ipc_kcall*`) into user services. Pre-start `proc_set_tier` / `proc_fork_cfg` allows monotonic hierarchical sub-DAG elevation (`parent->tier <= child->tier <= PROC_TIER_USER_MAX`, with `[PROC_TIER_SVC_MIN..PROC_TIER_MAX]` reserved for `initproc`) while rejecting tier lowering or post-`proc_resume` runtime mutation.
- **Killable waits**: Blocking IPC and service waits must check `killed()` so terminated clients and services exit promptly (non-interruptible exit-cleanup hooks still unwind cleanly on `EIPC_DEAD`).

## 4. Service Fault Isolation & Recovery Policy

- **No blind RPC replay**: Never silently replay uncertain non-idempotent writes across a service restart.
- **Generation invalidation**: Invalidate stale endpoints/handles across service restarts so old sessions fail cleanly instead of silently re-opening reused paths, and drain in-flight requests before a restarted service resumes I/O.
- **Per-device DMA exit quiescence & fail-stop (`SYSCALL_MASK_PMEM` decoupling)**: Keep `pmem` (`SYSCALL_MASK_PMEM`) pure pinned physical memory with zero device coupling or deferred quarantine (freeing pages immediately in `sys_pmem_free` and `pmem_cleanup`). On process exit/abort, quiesce hardware DMA per owned `dev_id` via `hal_dev_quiesce_dma(dev_id)` and unmap `devmaps[]` strictly before freeing process memory (`pmem_cleanup` and `releaseproc_mem`); if `hal_dev_quiesce_dma(dev_id) < 0`, permanently retain `(1U << dev_id)` in `claimed_devs` to fail-stop that broken device so no service can restart on it.
- **Valid fault-injection triggers**: Because xv6 maps user `.text` readable at VA `0x0`, fault-injection tests must provoke an illegal **write** (e.g., write to VA `0x0` or an unmapped address), not a NULL read.

## Verification

Verify both kernel targets serially, run the repository static check (including kernel-IPC and shared-ABI purity), and run the dual-architecture `microkernel` runtime suite (covering `ipctest`, `fdtest`, `constest`, `bcachetest`, `vfsrecovertest`, and 2× `svcrecovertest`):

```bash
make -C src ARCH=riscv kernel/kernel && make -C src ARCH=loongarch kernel/kernel
python3 .github/scripts/check_repo.py
make microkernel && make run && make loongarch_microkernel && make run
```
