# 双架构用户态设备内存映射（`dvmmap` / `dvmunmap`）设计与实现

- **日期**：2026-12-03
- **作者**：z0z0r4
- **工具**：Antigravity CLI
- **模型**：Gemini 4

## 任务说明

围绕用户态设备驱动服务（如 `virtio_diskd`、`consdrvd`）直接访问硬件 MMIO 寄存器的需求，设计与实现双架构 `dvmmap` / `dvmunmap` 系统调用：
1. 在 `TRAPFRAME` 下方划出专用 1 GiB 虚拟地址窗口 `[DEV_MMIO_BASE, DEV_MMIO_TOP)` 并收紧 `sbrk`/`exec`/`uvmalloc`/`uvm_resolve_kva` 上界，杜绝 `uvmfree`/`uvmcopy` 误将 MMIO 物理地址送入 `kfree` 或 COW 引用计数；
2. 完成 RISC-V 与 LoongArch64 双架构页表属性适配（LoongArch64 强制 `MAT=0` 强序非缓存、剥离 `DMWIN` 高位掩码并保留页内偏移如 `UART0 +0x1e0`）与 HAL 物理地址白名单门控，预留 `devmap_check_perm` 供后续 `PFLAG_SERVICE`/能力体系无缝接入；
3. 采用单遍最高水线 `max_end` 快速路径 + 空间不足时回退空洞扫描的两段式虚拟区间分配策略，并在 `kexit`/`freeproc`/`kexec` 全生命周期按 `do_free=0` 安全卸载。

## Prompt

~~~text
帮我添加一个 dvmmap 系统调用，用于将设备内存映射到用户虚拟内存里面，你规划一下

用 uint64 dvmmap(uint64 pa, uint64 size)，需要 dvmunmap。具体说一下你要如何实现 PFLAG_SERVICE？现在 xv6 根本没有权限系统

是的，你先忽略权限问题，去实现

devmap_alloc_va 会不会做的太复杂了，直接从最后一个  devmaps 里面的槽位取最后一个已分配的 vm_end 往后开始分配不行吗

是的，你把 fastpath改成这样，除非这样没有空间分配了，才回到刚刚的搜索，并且扩大虚拟窗口
~~~
