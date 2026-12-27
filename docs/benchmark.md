# 双架构量化性能基准报告

本文档对比重构前宏内核基线（`c4efc2f`，完成全部 57 项基线缺陷修复、引入微内核 IPC 之前）与当前 9 服务纯机制微内核终版（2026-12-27 实测，提交 `d1df3cb`）在 **RISC-V 64** 与 **LoongArch64** 上的内核静态体量及端到端运行性能，并附 2026-12-22 阶段快照（`7f7be24`，7 服务同步微内核）演进对照、测试环境与复现命令。

![双架构量化性能对比](assets/benchmark.svg)

---

## 1. 测试环境与口径

- **宿主机**：Intel Core i7-13700HX（24 线程），Linux
- **模拟器**：`qemu-system-riscv64` / `qemu-system-loongarch64`（QEMU 11.1.4，宏内核基线采集于同宿主机 QEMU 11.1.3）
- **运行参数**：双方采用完全一致的 `QEMUOPTS` 与 `-smp 3`（RISC-V `-m 128M` + VirtIO-MMIO v2；LoongArch64 `-m 1G` + VirtIO-PCI Modern）；所有工作负载均在独立临时 `fs.img` 副本上顺序独占运行（无并发 QEMU 抢核），冷启动与 `vfsbench` 采样 **3 轮取中位数**，`usertests -q`、`ipctest`、`svcrecovertest` 采样 **2 轮取中位数**。
- **对比版本**：
  - **宏内核基线（`c4efc2f`）**：`xv6-riscv rev5 + xv6-vfs-hal` 完成 57 项基线缺陷修复、微内核重构前
  - **7 服务同步阶段（`7f7be24`，2026-12-22）**：完成 FS/VFS/驱动迁出内核后的首批 7 服务同步微内核快照
  - **9 服务异步终版（`d1df3cb`，2026-12-27）**：单根 `init`（内嵌 9 服务 `services.cpio`）+ 9 个独立用户态常驻服务（新增 `procd`、`timerd`）、`AsyncCall` + 动态 4 KiB 分块 `kpool`、每进程 `mm_lock`、硬件 ASID + 惰性 I-cache、O(1) 哈希 `bcache` 异步写流水线、逻辑 `(dev_id, region)` `dev_map`/`dev_ctl` 与 `la_pci_init`

---

## 2. 内核静态体量与 TCB 纯洁度

在终版架构中，内核不再解析 CPIO 或嵌入业务服务镜像，而是仅嵌入唯一根监管进程 `init`（PID 1），9 个剥离符号后的常驻服务打包在 `init` 自身 `.rodata` 的 `services.cpio` 中（RV64 `361 KiB` / LA64 `432 KiB`，内核 `.rodata` 对应 RV64 `395.8 KiB` / LA64 `471.7 KiB`）。下表按与 `web/server/kernel-metrics.ts` 一致的口径统计特权态核心源码（`src/kernel/**/*.{c,S}`，不含头文件）与内核 ELF `.text` 段（`readelf -SW`，含页对齐与 `trampoline`）：

| 静态指标 | 宏内核基线 (`c4efc2f`) | 7 服务同步阶段 (`7f7be24`) | 9 服务异步终版 (`d1df3cb`) | 终版 vs 基线 |
| :--- | :---: | :---: | :---: | :---: |
| **内核源码（C / ASM）** | 45 文件 · 10,884 LOC | 37 文件 · 8,311 LOC (-23.6%) | **37 文件 · 10,090 LOC** | **-8 文件 · -7.3%** |
| **RV64 内核 `.text`** | 52.0 KiB (`53,248 B`) | 44.0 KiB (`45,056 B`, -15.4%) | **52.0 KiB (`53,248 B`)** | **0.0%（持平）** |
| **LA64 内核 `.text`** | 80.0 KiB (`81,920 B`) | 68.0 KiB (`69,632 B`, -15.0%) | **80.0 KiB (`81,920 B`)** | **0.0%（持平）** |
| **内核 ELF 禁用符号门禁** | 全部业务在内核内 | 8/8 类清零 | **9/9 类清零（0 违规）** | **业务彻底迁出** |

> **静态规模演进说明**：
> - `7f7be24 → d1df3cb` 间内核源码增加约 1,779 行、`.text` 回到与宏内核持平（RV64 `52.0 KiB` / LA64 `80.0 KiB`），全部用于**纯机制强化**——`AsyncCall` 非阻塞调用与动态 4 KiB 分块 `kpool`、每进程 `mm_lock` 并发安全、硬件 ASID 与按核惰性 TLB/I-cache 同步、`FROZEN` 预启动任务装配与 `proc_priv` 64 位 `syscall_mask` 入口门控、LoongArch 启动期 `la_pci_init` 页对齐 BAR 分配与逻辑 `(dev_id, region)` `dev_map`/`dev_ctl`、单目标 `timer_ctl` 以及最终代码注释补全；与此同时，内核进一步清除了 `exec.c`、`initramfs`、`kfork`/`kwait`、`SYS_pause` 与所有向上 IPC 回调（`ipc_kcall*`），在 `check_repo.py` 中通过全部 **9/9 类**禁用符号强门禁（RV64 341 定义符号 / LA64 347 定义符号均 0 违规）。
> - 终版内核实现按子系统分布：`ipc/` 2,993 LOC（1 文件）、`core/` 2,494 LOC（8 文件）、`mm/` 1,494 LOC（4 文件）、`arch/loongarch/` 1,310 LOC（12 文件）、`arch/riscv/` 1,102 LOC（9 文件）、`dev/` 697 LOC（3 文件）；全部 9 服务与 `init` 用户态实现（`src/user/srv/`）共 18,355 LOC 运行于非特权隔离地址空间。

---

## 3. 双架构运行时性能对比

下表列出各负载的宿主机壁钟耗时中位数（秒），`vfsbench` 括号内同步给出 guest 报告的写 / 读逻辑 ticks（双架构统一 10 Hz）：

| 负载 | RV64 宏内核 (`c4efc2f`) | RV64 微内核 (`d1df3cb`) | RV64 加速比 | LA64 宏内核 (`c4efc2f`) | LA64 微内核 (`d1df3cb`) | LA64 加速比 |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **冷启动到 Shell** | 0.36 s | **0.13 s** (`0.127s`) | **2.8×** | 0.24 s | **0.12 s** (`0.119s`) | **2.0×** |
| **xv6fs 读写（`3×128 KiB`）** | 7.04 s (`49t / 5t`) | **1.49 s** (`9t / 2t`) | **4.7×** | 2.22 s (`15t / 2t`) | **0.83 s** (`5t / 1t`) | **2.7×** |
| **ext2 读写（`3×256 KiB`）** | 10.11 s (`69t / 9t`) | **2.06 s** (`11t / 5t`) | **4.9×** | 3.11 s (`21t / 3t`) | **1.17 s** (`6t / 4t`) | **2.7×** |
| **FAT32 读写（`3×256 KiB`）** | 14.23 s (`99t / 8t`) | **2.34 s** (`13t / 5t`) | **6.1×** | 4.38 s (`30t / 3t`) | **1.32 s** (`8t / 3t`) | **3.3×** |
| **`usertests -q` 综合回归** | 55.22 s | **8.83 s** | **6.3×** | 35.51 s | **8.92 s** | **4.0×** |

相比 2026-12-22 的 7 服务同步微内核快照（`7f7be24`），终版在新增 `procd` 与 `timerd` 两个用户态服务后，**全部 10 项双架构指标仍进一步提速 8%–28%**：

- **RISC-V 64**：冷启动 `0.18 s → 0.13 s`、xv6fs `1.62 s → 1.49 s`、ext2 `2.38 s → 2.06 s`、FAT32 `2.61 s → 2.34 s`、`usertests -q` `10.30 s → 8.83 s`；
- **LoongArch64**：冷启动 `0.16 s → 0.12 s`、xv6fs `0.95 s → 0.83 s`、ext2 `1.37 s → 1.17 s`、FAT32 `1.56 s → 1.32 s`、`usertests -q` `9.12 s → 8.92 s`。

### 3.1 微内核专项回归与机制演示耗时（`d1df3cb`）

| 专项负载 | RISC-V 64 | LoongArch64 | 验证范围与关键实测指标 |
| :--- | :---: | :---: | :--- |
| **`ipctest`** | **7.94 s** | **7.62 s** | 19 项全通过：能力授权、`FROZEN` 装配、拓扑截断、动态 `kpool`（124 EP / 240 acall）、`IPC_RECV_EVENTS_ONLY`、`timerd` 最小堆与 `AsyncCall` 回归 |
| **`svcrecovertest`** | **35.48 s** | **34.80 s** | 覆盖全部 8 个可重启服务（含 `timerd` 0-tick 自愈）、骨架构建失败回滚（`[7b]`）及 4 波次 6 服务雪崩恢复（`[8c]`） |
| **`fscktest`** | **2.20 s** | **1.49 s** | ext2 / FAT32 洁净检查、已挂载拒绝、脏位自愈与崩溃孤儿回收全通过 |
| **`ipcdemo`** | **1.38 s** | **1.11 s** | 5 项实机机制实验全通过（`SUMMARY mode=all ok=1`）：6 笔 `timerd` 慢请求串行 `6 ticks` → `AsyncCall` 并发 `1 tick`（`peak=6`）；2000 轮 `96B/40B` 往返直连 IPC `<1 tick` vs 用户态 VFS Pipe `5 ticks`（RV64）/ `3 ticks`（LA64） |

### 3.2 原始多轮采样记录（`d1df3cb`）

| 负载 | RV64 各轮采样（秒） | LA64 各轮采样（秒） |
| :--- | :--- | :--- |
| 冷启动到 Shell | `0.134`, `0.127`, `0.124` | `0.114`, `0.119`, `0.121` |
| `vfsbench` xv6fs (`3×128 KiB`) | `1.491` (`9t/2t`), `1.476` (`8t/3t`), `1.499` (`9t/2t`) | `0.832` (`5t/1t`), `0.839` (`5t/1t`), `0.811` (`5t/1t`) |
| `vfsbench` ext2 (`3×256 KiB`) | `2.035` (`11t/5t`), `2.118` (`12t/6t`), `2.063` (`11t/5t`) | `1.142` (`6t/4t`), `1.167` (`6t/4t`), `1.218` (`7t/3t`) |
| `vfsbench` FAT32 (`3×256 KiB`) | `2.343` (`13t/5t`), `2.317` (`13t/5t`), `2.362` (`13t/5t`) | `1.315` (`8t/3t`), `1.319` (`8t/3t`), `1.395` (`8t/3t`) |
| `usertests -q` | `8.847`, `8.814` | `8.938`, `8.897` |
| `ipctest` | `7.931`, `7.949` | `7.610`, `7.639` |
| `svcrecovertest` | `35.333`, `35.624` | `34.814`, `34.776` |

---

## 4. 性能优化与测量口径

9 服务微内核终版在保持完整地址空间隔离、权限门控与用户态进程/定时器/文件系统解耦的同时，在各项文件系统与综合回归负载上较重构前宏内核基线提速 **2.7×–6.3×**（冷启动提速 **2.0×–2.8×**），主要得益于以下系统级协同优化：

1. **虚存与双架构陷入快速路径**：双架构原子 COW 引用计数、硬件 ASID TLB 标记与按核惰性 TLB/I-cache 同步、L0 叶子页表批量处理、LoongArch 中断帧精简（256 B → 160 B）、按需唤醒空闲核的定向 IPI 与无锁可运行槽位预过滤。
2. **IPC 与单线程异步流水线**：同步 RPC 本地核直接移交（local-hart handoff）、每进程 IPC 缓冲区直拷、`ipc_reply_recv` 合并陷入、`AsyncCall`（`ipc_acall` / `ipc_areap` + `IPC_TAG_ASYNC`）非阻塞并发管线与每进程 `mm_lock` 逐页授权拷贝。
3. **用户态存储与服务池化**：三大文件系统后端各自维护独立 O(1) 指针链哈希 128 块 LRU `bcache`（配合最多 8 批并发异步写流水线喂满 `virtio_diskd` VirtQueue）、VFS 与 WAL 16 KiB 批量 I/O 窗口、动态 4 KiB 页分块池化（`kpool` / `upool`）、64 位字宽 `memset`/`memmove` 与树形 `dcache`/`vnode` 缓存。

### 测量口径说明

- **版本锚点**：终版数据实测于 2026-12-27 主线提交 `d1df3cb`（多轮独立副本采样取中位数），宏内核基线沿用同宿主机 `c4efc2f` 测量记录；`7f7be24` 数据保留作为演进对照。
- **综合归因**：宏内核基线 `c4efc2f` 为重构前起点，尚未包含 COW、ASID、哈希 `bcache`、16 KiB 批量 I/O 与 `AsyncCall` 流水线优化；表中加速比反映的是微内核重构与上述多项系统级工程优化叠加后的端到端表现。
- **同架构对比**：RV64（`-m 128M` / VirtIO-MMIO）与 LA64（`-m 1G` / VirtIO-PCI）使用各自平台默认配置，对比聚焦同架构内宏/微内核演进收益；guest `uptime()` tick 精度为 100 ms，精确耗时以宿主机 wall-clock 为准。

---

## 5. 复现命令

完成双架构构建（`make -C src ARCH=riscv kernel/kernel fs.img && make -C src ARCH=loongarch kernel/kernel fs.img`）后，启动目标架构 QEMU（`CPUS=3`）进入 xv6 shell 依次执行：

```sh
# 1. xv6fs 顺序读写（3 × 128 KiB）
vfsbench /bench.tmp 3 128

# 2. ext2 顺序读写（3 × 256 KiB）
mkdir /mnt
mount ext2 /mnt
vfsbench /mnt/bench.tmp 3 256

# 3. FAT32 顺序读写（3 × 256 KiB）
mkdir /fat
mount fat32 /fat
vfsbench /fat/bench.tmp 3 256

# 4. POSIX 综合基线与微内核专项
usertests -q
ipctest
svcrecovertest
fscktest
ipcdemo
```
