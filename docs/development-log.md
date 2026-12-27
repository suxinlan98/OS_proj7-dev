# AI 辅助的 xv6 微内核化重构：项目开发日志

- **项目名称：** HN-xv6（胡闹 OS）
- **项目仓库：** [suxinlan98/OS_proj7-dev](https://github.com/suxinlan98/OS_proj7-dev)
- **编写团队：** 胡闹 OS（罗康予、林梓森、苏莘岚）

本项目以 MIT `xv6-riscv rev5` 与 2026 年北航扩展版（`xv6-vfs-hal`）为基础，面向 RISC-V64 与 LoongArch64 双架构开展微内核化重构。核心目标是将 VFS、文件系统、块设备驱动、Console 和串口等业务迁出内核，交由独立用户态服务承担；内核收敛为进程与虚拟内存管理、IPC、Capability、异常与中断处理以及硬件资源授权等基础机制。目前系统由 `init` 管理九个用户态服务：`procd`、`timerd`，以及 `uartd`、`consoled`、`virtio_diskd`、`xv6fsd`、`ext2d`、`fat32d`、`vfsd` 七个核心服务。

整体开发围绕三条主线推进：将文件系统与设备 I/O 全栈迁往用户态；建立支撑服务协作的 IPC、Capability 与硬件资源管理机制；打通服务退出清理、崩溃自愈、文件系统一致性以及双架构持续回归。后期进一步补齐了单线程服务的异步处理能力、宿主机实机 Web 演示控制台、Docker 集成与完整设计文档。

相关材料：

- 系统设计方案：[`docs/design/`](design/README.md)
- 优势与创新点分析：[`docs/innovation-analysis.md`](innovation-analysis.md)
- AI 辅助开发说明与 Prompt：[`docs/ai-assisted-development.md`](ai-assisted-development.md)、[`docs/AI_prompts/`](AI_prompts/README.md)
- 仓库结构、构建与测试入口：根目录 [`README.md`](../README.md)

## 目录

- [第一章：开发路线与重要进展](#第一章开发路线与重要进展)
  - [1.1 开发阶段概览](#11-开发阶段概览)
  - [1.2 重要阶段成果](#12-重要阶段成果)
- [第二章：主要问题与解决方法](#第二章主要问题与解决方法)
  - [2.1 IPC 与 Endpoint 生命周期管理](#21-ipc-与-endpoint-生命周期管理)
  - [2.2 服务崩溃后的资源清理与恢复](#22-服务崩溃后的资源清理与恢复)
  - [2.3 文件系统崩溃一致性与自愈](#23-文件系统崩溃一致性与自愈)
  - [2.4 单线程服务阻塞与异步处理](#24-单线程服务阻塞与异步处理)
  - [2.5 双架构硬件适配与平台问题](#25-双架构硬件适配与平台问题)
- [第三章：阶段性测试情况](#第三章阶段性测试情况)
- [第四章：团队开发者与协作方式](#第四章团队开发者与协作方式)
  - [4.1 团队开发者](#41-团队开发者)
  - [4.2 实际开发与协作方式](#42-实际开发与协作方式)
  - [4.3 协作特点](#43-协作特点)
- [第五章：比赛收获](#第五章比赛收获)

## 第一章：开发路线与重要进展

### 1.1 开发阶段概览

以下按实际演进脉络划分为六个阶段，开发过程中各条工作线并行推进、存在时间交叉：

| 阶段 | 时间与阶段目标 | 主要实现进展 | 代表性提交或 PR |
|---|---|---|---|
| 一 | 2026-11-24 至 11-25：完成基线诊断与架构探索，验证双架构可行性 | 梳理 xv6 与 2026 BUAA 扩展环境基线，明确内核与用户态服务边界；完成 LoongArch 副核最小探针、服务进程槽位预留、双架构构建隔离与 CI | [`e5fcf65`](https://github.com/suxinlan98/OS_proj7-dev/commit/e5fcf65f8ca5d1de762113ed28eb7dd7c83f6f99)、[`d8ba077`](https://github.com/suxinlan98/OS_proj7-dev/commit/d8ba077a8e0f8491d89e68a18e4efb811b3321bf)、[`8dc9d7c`](https://github.com/suxinlan98/OS_proj7-dev/commit/8dc9d7cd19a363fbdbceadd41f0aded66507c24b)、PR [#1](https://github.com/suxinlan98/OS_proj7-dev/pull/1) |
| 二 | 2026-11-26 至 12-06：建立 IPC 与内存传递基础，启动用户态驱动和 VFS | 实现 Endpoint、Capability、请求/回复与 IRQ 路由、initramfs、双架构 COW 和 IPC Grant；完成 `dvmmap`、`early_uart`、用户态 UART/Console、中心化 `vfsd` 及服务 Capability/IRQ 授权 | PR [#3](https://github.com/suxinlan98/OS_proj7-dev/pull/3)、[#6](https://github.com/suxinlan98/OS_proj7-dev/pull/6)、[#13](https://github.com/suxinlan98/OS_proj7-dev/pull/13)、[#14](https://github.com/suxinlan98/OS_proj7-dev/pull/14)、[`3cf7290`](https://github.com/suxinlan98/OS_proj7-dev/commit/3cf72905d48419decf7888bde52f9b0eb83be36b) |
| 三 | 2026-12-07 至 12-12：将文件系统与块 I/O 全栈迁移到用户态 | 引入固定物理内存分配、用户态 `virtio_diskd`、`bcache` 和 vnode 分层；迁移 `xv6fsd`、`ext2d`、`fat32d` 与用户态 VFS，移除内核文件系统、VFS 和旧块缓存；建立统一文件系统 ABI、ELF 字节流加载和符号门禁 | PR [#16](https://github.com/suxinlan98/OS_proj7-dev/pull/16)、[#18](https://github.com/suxinlan98/OS_proj7-dev/pull/18)、[#20](https://github.com/suxinlan98/OS_proj7-dev/pull/20)、[#23](https://github.com/suxinlan98/OS_proj7-dev/pull/23) |
| 四 | 2026-12-09 至 12-21：形成服务监督、资源回收与 IPC 生命周期闭环 | `init` 增加服务监督、重启退避与失败 spawn 清理；退出路径完成 IRQ/DMA 清理；IPC 引入单接收者与 `receiver_epoch`、`exec` 后旧状态清理和依赖拓扑 Tier；补齐 VFS 重挂载、恢复测试及多项驱动/缓存修复 | [`5d52fa4`](https://github.com/suxinlan98/OS_proj7-dev/commit/5d52fa4920deb27726649de4e0ca7ecc1cd05de5)、[`1a2e5c5`](https://github.com/suxinlan98/OS_proj7-dev/commit/1a2e5c5abfaa425e63eb77f9544c8317d26126e2)、[`e82324c`](https://github.com/suxinlan98/OS_proj7-dev/commit/e82324c16f97408b0d2cacf9f42716c033409736)、[`ea3afad`](https://github.com/suxinlan98/OS_proj7-dev/commit/ea3afad99e0bcc54d14a03e8bc85b42ed5a1129e)、[`3563e5a`](https://github.com/suxinlan98/OS_proj7-dev/commit/3563e5ac7dd4e0af894b5597728fa92941e338c0) |
| 五 | 2026-12-19 至 12-23：完善文件系统自愈、审计修正与性能优化 | 补齐 `execve` 与环境变量/PATH；增加 ext2/FAT32 dirty-bit 自愈、fsck v2 和自动重挂载；推进架构清理、dcache、并行测试与多项性能优化；复核审计计划并修复全部确认问题，引入 Capability 具名查找与 trap/ecall 路径优化 | PR [#72](https://github.com/suxinlan98/OS_proj7-dev/pull/72)、[#81](https://github.com/suxinlan98/OS_proj7-dev/pull/81)、[`f50f994`](https://github.com/suxinlan98/OS_proj7-dev/commit/f50f9948b2a23b8dbb01e927ef7dcabbb6ddbe08)、[`58a87ba`](https://github.com/suxinlan98/OS_proj7-dev/commit/58a87ba9e0c6a2eab6e41b8c493e11be2681d418)、PR [#88](https://github.com/suxinlan98/OS_proj7-dev/pull/88) |
| 六 | 2026-12-23 至 12-25：完善异步机制并完成首批交付材料 | 完成 Console TX 背压处理、每进程 `mm_lock`、AsyncCall 与异步文件系统路径；落地宿主机 Web 控制台与 Docker 集成、系统设计方案、答辩 PPT 与全套项目文档 | PR [#89](https://github.com/suxinlan98/OS_proj7-dev/pull/89)、[#90](https://github.com/suxinlan98/OS_proj7-dev/pull/90)、[#91](https://github.com/suxinlan98/OS_proj7-dev/pull/91)、[#92](https://github.com/suxinlan98/OS_proj7-dev/pull/92)、[#93](https://github.com/suxinlan98/OS_proj7-dev/pull/93) |
| 七 | 2026-12-25 至 12-27：完成 9 服务纯机制微内核收口与全量验证 | 落地 `FROZEN` 预启动装配、用户态 `procd` 与流式 ELF64 装载、`init` 内嵌 9 服务 `services.cpio`（移除内核 `initramfs`/`exec.c`）、64 位 `syscall_mask` + `proc_priv`、动态 `kpool`、用户态 `timerd` 与事件驱动 `init`、64 位切片 `BLK_SLICE_BADGE`、统一异步 VFS 恢复与 `ETXTBSY`、分层 Console 异步收发、逻辑 `dev_map`/`dev_ctl`/`la_pci_init`、多服务雪崩恢复与 `/ipcdemo`、Web 控制台 9 服务/8 步导览/SMP 切换同步，以及双架构 28/28 全量回归与性能复测 | PR [#96](https://github.com/suxinlan98/OS_proj7-dev/pull/96)–[#111](https://github.com/suxinlan98/OS_proj7-dev/pull/111)、[`d1df3cb`](https://github.com/suxinlan98/OS_proj7-dev/commit/d1df3cb94168780261b9699789a64e7fdaf34d50) |

### 1.2 重要阶段成果

**基线探索与双架构起步（阶段一）。** 完成 xv6 与 2026 BUAA 扩展环境基线诊断，明确内核与用户态服务边界，并打通 LoongArch64 副核启动、双架构构建隔离与 CI 流水线（PR [#1](https://github.com/suxinlan98/OS_proj7-dev/pull/1)）。

**IPC、内存传递与用户态服务起步（阶段二）。** 建立 Endpoint、Capability、IRQ 路由与内存传递基础，完成用户态 UART、Console 与中心化 `vfsd` 骨架，接入服务 Capability/IRQ 授权（PR [#13](https://github.com/suxinlan98/OS_proj7-dev/pull/13)、[#14](https://github.com/suxinlan98/OS_proj7-dev/pull/14)、[`3cf7290`](https://github.com/suxinlan98/OS_proj7-dev/commit/3cf72905d48419decf7888bde52f9b0eb83be36b)），同步修复 WAL 并发写准入与崩溃测试驱动问题。

**文件系统与块 I/O 全栈迁移（阶段三）。** 将 `virtio_diskd`、`bcache`、xv6fs、ext2、FAT32 和用户态 VFS 全面迁出内核，建立统一文件系统 ABI 与内核零文件概念的 ELF 字节流装载路径，清空内核中的文件系统、VFS 与旧块缓存代码（PR [#16](https://github.com/suxinlan98/OS_proj7-dev/pull/16)、[#18](https://github.com/suxinlan98/OS_proj7-dev/pull/18)、[#20](https://github.com/suxinlan98/OS_proj7-dev/pull/20)、[#23](https://github.com/suxinlan98/OS_proj7-dev/pull/23)）。

**服务监督、资源回收与 IPC 生命周期收敛（阶段四）。** 落地 `init` 服务监督与重启退避、退出路径设备资源清理、IPC 单接收者代次与依赖拓扑，并补齐 VFS 重挂载、服务恢复测试及多项驱动与缓存修复（PR [#27](https://github.com/suxinlan98/OS_proj7-dev/pull/27)、[#29](https://github.com/suxinlan98/OS_proj7-dev/pull/29)、[#44](https://github.com/suxinlan98/OS_proj7-dev/pull/44)、[#48](https://github.com/suxinlan98/OS_proj7-dev/pull/48)、[#49](https://github.com/suxinlan98/OS_proj7-dev/pull/49)、[#52](https://github.com/suxinlan98/OS_proj7-dev/pull/52)、[#56](https://github.com/suxinlan98/OS_proj7-dev/pull/56)）。

**文件系统自愈、审计修正与性能优化（阶段五）。** 补齐 `execve`、环境变量与 `PATH` 支持，完成 ext2/FAT32 dirty-bit 自愈、`fsck` v2、自动重挂载、多轮审计整改与 Capability 具名查找，推进文件 I/O、缓存、IPC 与双架构陷入路径优化（PR [#72](https://github.com/suxinlan98/OS_proj7-dev/pull/72)、[#81](https://github.com/suxinlan98/OS_proj7-dev/pull/81)、[#85](https://github.com/suxinlan98/OS_proj7-dev/pull/85)、[#88](https://github.com/suxinlan98/OS_proj7-dev/pull/88)），并同步适用的 2026 xv6-riscv 上游修复（PR [#79](https://github.com/suxinlan98/OS_proj7-dev/pull/79)）。

**异步机制完善与项目交付（阶段六）。** 完成 Console TX 背压、每进程 `mm_lock` 与 `AsyncCall`，并将异步流水线扩展至 `bcache`、WAL 与 `vfsd` 核心文件操作路径（PR [#89](https://github.com/suxinlan98/OS_proj7-dev/pull/89)、[#90](https://github.com/suxinlan98/OS_proj7-dev/pull/90)、[#91](https://github.com/suxinlan98/OS_proj7-dev/pull/91)）。

**Web 控制台与 Docker 集成（PR [#92](https://github.com/suxinlan98/OS_proj7-dev/pull/92)、[#100](https://github.com/suxinlan98/OS_proj7-dev/pull/100)）。** 新增并持续演进 `web/` 宿主机演示控制台（运行在宿主机侧，独立于 Guest 内核与常驻服务），提供基于真实 QEMU PTY 的双架构交互终端、12 节点（含 9 核心服务）实时拓扑与三卷浏览、8 步交互式图文导览、1–8 核实时 SMP 核数切换、磁盘 ELF 9/9 符号门禁与 LOC 实读、`/ipcdemo` 机制实验与一键全 8 服务雪崩自愈，配套 `make web` 与 Docker 开发镜像。

**系统设计方案与交付材料（PR [#93](https://github.com/suxinlan98/OS_proj7-dev/pull/93) 及收口同步）。** 输出 `docs/design/design-proposal.md` 与对应 Word 版（`design-proposal.docx`）、10 幅系统机制示意图、10 幅双架构性能/体量/公平隔离税对比图及原始数据表，建立 `macro-raw`（`c4efc2f`）/ 公平对齐宏内核 `macro-ctrl` / 当前 9 服务微内核三路对照基准，同时完成答辩 PPT 与全套文档体系整理。

**9 服务微内核收口与内核纯机制化（PR [#96](https://github.com/suxinlan98/OS_proj7-dev/pull/96)–[#109](https://github.com/suxinlan98/OS_proj7-dev/pull/109)）。** 将进程管理与流式 ELF64 装载迁入用户态 `procd`（Tier 105），将 9 个服务打包为 `services.cpio` 嵌入 `init` 用户态镜像并移除内核 `initramfs` 与 `exec.c`；引入 `struct proc_priv` 64 位 `syscall_mask` 入口门控、4 KiB 页分块动态 `kpool` 与 96 B 定型消息信封 `struct ipc_msg`（`IPC_MSG_REQUEST` / `IPC_MSG_NOTIFY` / `IPC_MSG_ASYNC`）；将定时器多路复用迁入叶子服务 `timerd`（Tier 135）并使 `init` 彻底事件驱动；为块驱动引入 64 位逻辑切片 `BLK_SLICE_BADGE`，在 VFS 中统一根/非根卷异步事务恢复并落地 `ETXTBSY` 互斥，将 Console 收发完全解耦为自顶向下 `AsyncCall` + 分层通知，并用零物理地址暴露的逻辑 `(dev_id, region)` `dev_map`/`dev_ctl` 与 `la_pci_init` 取代旧物理 `dvmmap`。通过 `check_repo.py` 全部 9/9 类内核 ELF 禁用符号强门禁。

**服务批量退出处理与 IPC 演示（PR [#110](https://github.com/suxinlan98/OS_proj7-dev/pull/110)）。** `init` 改进多服务并发退出时的批量下线处理与快速崩溃计数判定，避免依赖未恢复的探测期服务退出被误计入快速崩溃；`svcrecovertest` 新增 `[8c]` 4 波次、6 服务雪崩恢复用例并接入 `microkernel` 自动化测试套件；`ipcdemo` 覆盖 `badge`、`topo`、`grant`、`async`、`bench` 五类实机演示场景，接入 Web 控制台视图 `04`。

## 第二章：主要问题与解决方法

### 2.1 IPC 与 Endpoint 生命周期管理

**问题：** 服务用户态化后，请求、回复、通知和能力授予均跨越进程边界。服务可能异常退出、通过 `exec` 替换映像或被 `init` 重启，Endpoint 也会经历接收者更替。若旧接收者或旧进程槽位的状态未及时失效，容易引发退出路径死锁、陈旧通知/回复串台、`exec` 残留等待以及同步调用环路。

**处理：** 将 IPC 状态与进程映像及接收者代次绑定。进程退出时先拆除 IPC 再通知其他服务；建立单接收者 `CAP_R` 所有权与 `receiver_epoch` 代次标记，使旧通知和旧回复对新实例自动失效；`exec` 时清理镜像关联的在途 IPC 状态与阻塞回复者；通过 `topo_tier` / `EIPC_TOPO` 对服务同步调用施加单向拓扑约束并拒绝同步自调用；以进程内具名 Capability 查找替代硬编码槽号，并统一跨进程操作与 `fork` 路径的锁顺序。

**成果：** 相关改进合入 PR #27、#48、#49、#52、#80、#82 和 #84，代表性提交包括 [`5d52fa4`](https://github.com/suxinlan98/OS_proj7-dev/commit/5d52fa4920deb27726649de4e0ca7ecc1cd05de5)（`kexit` 先拆 IPC）、[`e82324c`](https://github.com/suxinlan98/OS_proj7-dev/commit/e82324c16f97408b0d2cacf9f42716c033409736)（单接收者与 `receiver_epoch`）、[`ea3afad`](https://github.com/suxinlan98/OS_proj7-dev/commit/ea3afad99e0bcc54d14a03e8bc85b42ed5a1129e)（`exec` 清理）、[`3563e5a`](https://github.com/suxinlan98/OS_proj7-dev/commit/3563e5ac7dd4e0af894b5597728fa92941e338c0)（依赖拓扑 Tier）和 [`6f29c21`](https://github.com/suxinlan98/OS_proj7-dev/commit/6f29c214beb25d93ea628d38cd041862036dc33b)（具名 Capability 查找）。`ipctest` 覆盖单接收者约束、拓扑截断、Capability 继承与 Grant 安全检查。

**设计边界：** 单接收者约束保证每端点接收权唯一；`topo_tier` 针对分层服务间的同步阻塞调用做方向检查，异步 `CAP_N` 通知与未分层进程走各自路径。错误码与具名能力约定属于跨服务共享接口，调整时同步维护。

### 2.2 服务崩溃后的资源清理与恢复

**问题：** 驱动或文件系统服务异常退出后，若 IRQ、MMIO 映射或 DMA 尚未停机，硬件可能在页表释放后继续访问物理页；若 VFS 与后端的挂载、打开文件、目录句柄和在途请求未随服务实例失效，新实例可能复用旧状态，造成调用方永久挂起或误操作旧对象。

**处理：** 将“服务实例失效”纳入显式状态机。`init` 负责服务监督、线性退避熔断与失败 `spawn` 清理；进程退出路径先完成 IRQ 回收与硬件 DMA quiesce，确认设备静止后再释放映射和物理页，无法确认安全时隔离页面。`vfsd` 在后端或自身重启后推进代次，使旧句柄诚实失效并按挂载类型自动重挂载；在途请求与阻塞读写及时唤醒并返回错误，应用侧按需重新打开资源。

**成果：** 代表性提交包括 [`1a2e5c5`](https://github.com/suxinlan98/OS_proj7-dev/commit/1a2e5c5abfaa425e63eb77f9544c8317d26126e2)（`init` 服务监管与退避，PR #29）、[`8f43e13`](https://github.com/suxinlan98/OS_proj7-dev/commit/8f43e1326995f77c68548322586cfd17034978ab)（退出前 IRQ/DMA quiesce，PR #56）、[`423d708`](https://github.com/suxinlan98/OS_proj7-dev/commit/423d708868e44d74a859634c175a83fd65373ade)（根挂载自动重挂与代次失效，PR #51）、[`06b2904`](https://github.com/suxinlan98/OS_proj7-dev/commit/06b290446c2d0a093ef47e757f2706ccd8f15b5d)（VFS 客户端重启重挂，PR #44）、[`a7f8872`](https://github.com/suxinlan98/OS_proj7-dev/commit/a7f887237b6157e0e960abe4781fd52fc1565f2c)（ext2/FAT32 自动重挂，PR #81）与 PR #105/#107/#110（`timerd` 0-tick 自愈、根/非根统一异步事务重挂与多服务雪崩恢复）。`svcrecovertest`、`vfsrecovertest` 与 `vfsinflighttest` 分别覆盖全部 8 个可重启常驻服务（含 `timerd` 与 4 波次 6 服务雪崩）崩溃自愈、活动挂载恢复与在途阻塞读写唤醒。

**服务监督批次处理（PR [#110](https://github.com/suxinlan98/OS_proj7-dev/pull/110)）。** `init` 先集中取出（drain）同批 `proc_reap()` 退出事件，更新对应服务的 PID 与 `probe cookie`，并将符合状态条件且 endpoint 有效的退出服务标记为 `SVC_DOWN`；待同批状态更新完成后，仅对退出前处于 `READY` 的服务按 manifest 中的 `down_notify` 配置发送通知。快速崩溃计数方面，只有退出前尚未 `READY` 且 `service_deps_ready(id)` 为假的探测期服务退出才跳过计数，并清除对应的 `svc_has_due`。已处于 `READY` 的服务，以及依赖为空或依赖已全部就绪的未 `READY` 服务退出，仍按原规则计数。原有快速崩溃窗口、最大重启次数与线性 backoff 策略保持不变。

**设计边界：** 恢复机制聚焦服务实例隔离、硬件资源安全回收与可用性重建；旧 FD、目录句柄与崩溃时在途 I/O 按设计显式失效，上层按需重新打开，磁盘写盘一致性由上层文件系统恢复机制保障。

### 2.3 文件系统崩溃一致性与自愈

**问题：** 文件系统与块缓存迁入用户态后，数据流跨越多个进程，服务崩溃可能发生在 WAL 提交、缓存回写、目录更新或 inode 释放中途。缺乏一致性恢复会导致元数据损坏或已 `unlink` 的孤儿对象泄漏，且 xv6fs、ext2、FAT32 三种格式各有不同的持久化模型。

**处理：** xv6fs 通过物理 redo WAL 重放已提交事务，并在挂载时扫描回收孤儿 inode 与目录；`bcache` 严格维护 `dirty`/`valid` 不变量并在 WAL abort 后失效脏缓存；ext2 与 FAT32 修正目录遍历与元数据一致性缺陷，基于超级块 `s_state` / `FAT[1]` 脏位标志在挂载时触发自愈检查，并配套用户态 `/fsck` 工具与 `VFS_OP_FSCK` 离线修复路径。

**成果：** 代表性工作包括 [`bc1772f`](https://github.com/suxinlan98/OS_proj7-dev/commit/bc1772fd838691570926f1d7445d391e60cd8e31)（WAL 并发公平准入）、PR #72（ext2/FAT32 脏位自愈与 `fsck` v2，含 [`989a249`](https://github.com/suxinlan98/OS_proj7-dev/commit/989a249504ea1572bc97a6547a16846abe4536b1)）、[`bb87bcb`](https://github.com/suxinlan98/OS_proj7-dev/commit/bb87bcb39f3c4510c1080248e18409c58937216c) 与 [`60b79f0`](https://github.com/suxinlan98/OS_proj7-dev/commit/60b79f011078f50e61808b319f56d8ddae18bb83)（bcache 与三大文件系统审计修正，PR #85）及 PR #81（自动重挂）。`tests/fsck/run.sh` 覆盖洁净检查、已挂载拒绝、孤儿回收与脏位自愈，`crash` 套件专门验证 WAL 崩溃恢复。

**设计边界：** 三套后端沿用各自格式的一贯恢复机制——xv6fs 依赖 WAL 日志协议与孤儿扫描，ext2/FAT32 依赖脏位标记与 `fsck` 自愈，面向服务崩溃和异常卸载场景提供磁盘元数据一致性修复。

### 2.4 单线程服务阻塞与异步处理

针对单线程事件驱动服务中的阻塞瓶颈，项目在不同层次分别落地了两套机制：Console TX 背压用于解决慢速串口输出链路拥塞，`AsyncCall` 则用于解耦文件与块存储的慢 I/O 请求。

#### Console TX 背压与延迟回复

**问题：** Console 输出沿 `vfsd → consoled → uartd` 传递。串口波特率远低于 CPU，大块输出很容易填满 `uartd` 发送环；若驱动同步等待，会沿着调用链阻塞 `consoled` 与 `vfsd`，连带卡住其他文件请求。

**处理：** 引入显式背压与低水位唤醒机制：`uartd` / `consoled` 在缓冲不足时立即返回 `UART_AGAIN` / `CONSOLE_AGAIN`；待发送环占用降至低水位后，经 `CAP_N` 异步通知链逐级唤醒上游；`vfsd` 将未写完的用户请求挂入延迟回复队列并记录进度，在后续事件中分批推进直至完整写出。

**成果：** [`51f50f3`](https://github.com/suxinlan98/OS_proj7-dev/commit/51f50f3818929f15f97612ef92e5bb3e2e05ff82) 落地非阻塞 Console TX、低水位通知与延迟回复（PR #89），`constest` 在连续大块并发输出场景下通过验证。

**设计边界：** 环形缓冲与低水位采用固定容量，持续高速输出时调用方按背压节奏推进；该机制专注终端输出流控，数据仍走同步 IPC Grant。

#### AsyncCall 与地址空间并发

**问题：** 在 `vfsd → *fsd`、`bcache`/WAL 或磁盘读路径上，同步 IPC 会让单线程服务在等待下游 I/O 期间无法响应其他请求。若调用方提交异步请求后继续运行，服务端稍后执行 Grant 拷贝时，调用方可能已发生 `fork`、`exec`、`exit` 或页表变化，必须同步协调地址空间安全与请求生命周期。

**处理：** 为每进程引入 `mm_lock`，统一保护页表变更与跨地址空间逐页拷贝，并按固定双进程锁序防止死锁。在此基础上实现基于静态槽位池的 `AsyncCall`（`ipc_acall` / `ipc_areap`），维护在途 Grant 计数、取消标记与接收者代次，在调用方退出或服务死亡时安全排空并回收槽位。服务侧通过 `vfs_async` 异步化读写、目录、执行加载、挂载与 `fsck`，并在 `bcache`、WAL 和 `fs_server` 中建立异步块流水线与读调度，同时保持共享 FD 偏移顺序与写屏障语义。

**成果：** [`dea90e2`](https://github.com/suxinlan98/OS_proj7-dev/commit/dea90e2a870a1c9d798b8fa1202cc7fec5dea876) 实现每进程 `mm_lock` 与跨空间 Grant 保护（PR #90）；[`384be0f`](https://github.com/suxinlan98/OS_proj7-dev/commit/384be0f41255bf732492a754acd6ddb3d19d3c65)（AsyncCall 原语）、[`724d7d9`](https://github.com/suxinlan98/OS_proj7-dev/commit/724d7d96c989e3e7cdc254259038898092435e97)（bcache/文件系统异步流水线）与 [`3136b34`](https://github.com/suxinlan98/OS_proj7-dev/commit/3136b3465c32964576dc7ee6207f4cd19b246a7b)（`vfsd` 异步化）合入 PR #91。`ipctest`、`fdtest`、`bcachetest` 分别覆盖异步提交/回收、Grant 安全、并发 VFS 与异步块流水线。

**设计边界：** `AsyncCall` 当前应用于 `bcache`、WAL、`fs_server` 与 `vfsd` 的内部慢 I/O 路径，用户程序仍保持原有同步文件接口；静态槽池与每进程配额（超额返回 `EIPC_BUSY`）构成明确的流控上限。

### 2.5 双架构硬件适配与平台问题

**问题：** RISC-V64 与 LoongArch64 在副核启动、IPI、中断控制器（PLIC vs LS7A APIC/EXTIOI）、VirtIO 传输层（MMIO vs PCI Modern）、DMA 复位顺序和 UART 中断行为上差异显著，必须在双架构上同步验证启动、中断与设备时序。

**处理：** 将架构差异收敛到 HAL 与 `src/kernel/arch/<arch>/`：通过 `hal_boot_secondary()`、`hal_irq_complete_on_hart()`、`hal_dev_quiesce_dma()` 等原语隔离平台细节；块驱动动态识别 VirtIO-MMIO 与 VirtIO-PCI，把 PCI Bus Master 启用延后到设备复位与队列配置完成之后；进程退出严格按“停中断 → quiesce DMA → 释映射与物理页”执行。构建目录隔离至 `build/<arch>/`，CI 以双架构矩阵持续回归。

**成果：** 代表性提交包括 [`d8ba077`](https://github.com/suxinlan98/OS_proj7-dev/commit/d8ba077a8e0f8491d89e68a18e4efb811b3321bf)（LoongArch 副核启动）、[`cdc7e72`](https://github.com/suxinlan98/OS_proj7-dev/commit/cdc7e72526c23625b464d2099c863371da709e9e)（PCI Bus Master 顺序，PR #50）、[`7dae73b`](https://github.com/suxinlan98/OS_proj7-dev/commit/7dae73b521ea2c59c5d52de141b7734a67e4c898)（关闭冗余 UART TX 中断，PR #45）、[`2e22c10`](https://github.com/suxinlan98/OS_proj7-dev/commit/2e22c10e6ea35f4292a8b1836000cdb32b1d08b6) / [`8f43e13`](https://github.com/suxinlan98/OS_proj7-dev/commit/8f43e1326995f77c68548322586cfd17034978ab)（DMA quiesce 与退出清理）及 [`58a87ba`](https://github.com/suxinlan98/OS_proj7-dev/commit/58a87ba9e0c6a2eab6e41b8c493e11be2681d418)（PLIC SMP 竞争与 LoongArch COREISR 修正，PR #84），并同步 2026 xv6-riscv 上游修复（PR #79）。

**设计边界：** 双架构适配针对仓库配置的 QEMU RISC-V64 与 LoongArch64 平台，DMA quiesce 覆盖当前驱动管理的 VirtIO-MMIO 与 VirtIO-PCI 块设备。

## 第三章：阶段性测试情况

项目建立了覆盖内核基线、公共 VFS、三类文件系统、IPC 与服务自愈、多核并发、WAL 崩溃恢复和 `fsck` 的双架构测试体系。下表汇总阶段性里程碑与 2026-12-27 最新主线全量验证记录：

| 测试来源 | 版本与环境 | 结果 |
|---|---|---|
| 全量并发回归 `make verify-all` | 提交 `d1df3cb`（2026-12-27）；RISC-V64 & LoongArch64，QEMU 11.1.4，`-smp 3`，6 路并发 | **28/28 套件全部 PASS**（总壁钟 133.8 s，含双架构 `microkernel` 19 项 `ipctest` + `svcrecovertest` `[8c]` 4 波次 6 服务雪崩 + `fsck` + `crash` 及 `check_repo.py` 9/9 ELF 符号门禁全绿） |
| 双架构量化性能基准 | 2026-12-27；i7-13700HX / QEMU 11.1.4，`-smp 3`，独立镜像顺序 3 轮采样中位数（三路控制变量对照） | 在对齐 ASID/COW/64 位拷贝/无锁调度/2K 管道的 `macro-ctrl` 公平对照下（`getpid` ≈ 1.0× 校准），如实测得 512 B `vfsbench` 隔离税 `1.86×–2.51×`、`procd` `2.3×–4.8×`、16 KiB 热缓存读收敛至 `1.70×/2.45×`；叠加系统级批写与 `dcache` 优化后相对起点 `c4efc2f` 端到端净提速 **2.7×–6.3×**；`/ipcdemo` 双架构 `SUMMARY mode=all ok=1`（详见 [`docs/benchmark.md`](benchmark.md)） |
| 历史里程碑 CI Run [51485433854](https://github.com/suxinlan98/OS_proj7-dev/actions/runs/51485433854) | 提交 `0346778`（2026-12-24）；RISC-V64 与 LoongArch64；含双架构 Baseline Quick 及各 12 项 VFS/SMP 套件 | 6/6 jobs 通过 |
| 历史本地 QEMU 验证 | 提交 `0346778`（2026-12-24）；RISC-V64，`-smp 1` | `constest`、`svcrecovertest`、`vfsinflight` 全部 PASS |

测试体系主要覆盖以下维度：

- xv6 POSIX 基线兼容与公共 VFS 语义（含 `ETXTBSY`、环境变量与 `$PATH`）；
- xv6fs、ext2、FAT32 三种文件系统的读写、持久化与挂载生命周期；
- IPC（19 项）、Capability、动态 `kpool`、`timerd`、服务故障自愈（8 个可重启服务 + `[8c]` 4 波次 6 服务雪崩）与服务间异步并发；
- SMP 多核调度、COW 与并发卸载压测；
- WAL 崩溃恢复、孤儿回收、dirty-bit 自愈与离线 `fsck`；
- `ipcdemo` 5 项实机机制对比实验（`badge` / `topo` / `grant` / `async` / `bench`，双架构均实测通过并集成于 Web 控制台视图 `04`）。

完整 28 项双架构测试矩阵与运行命令见 [`tests/README.md`](../tests/README.md)。

## 第四章：团队开发者与协作方式

### 4.1 团队开发者

项目由 **罗康予**（`z0z0r4`）、**林梓森**（`ffbecn`）、**苏莘岚**（`suxinlan98`/`suxinlan`）三位同学共同完成，指导教师为 **李丁丁**。

### 4.2 实际开发与协作方式

团队没有僵化划分“只写内核 / 只写测试 / 只写文档”的固定岗位，而是围绕具体模块和问题自然分工，各自负责对应特性的设计、编码与测试验证，在涉及共享 ABI、跨模块集成与全量回归时协同联调。

| 团队开发者 | 主要参与内容 | 代表性工作 |
|---|---|---|
| 罗康予 | IPC、Endpoint、Capability 与进程依赖拓扑；`receiver_epoch` 及 IPC 生命周期；地址空间并发保护与 `mm_lock`；Console TX 背压与异步处理；双架构陷入路径及相关内核优化。 | [`e82324c`](https://github.com/suxinlan98/OS_proj7-dev/commit/e82324c16f97408b0d2cacf9f42716c033409736)（单接收者与 `receiver_epoch`，PR #49）；[`ea3afad`](https://github.com/suxinlan98/OS_proj7-dev/commit/ea3afad99e0bcc54d14a03e8bc85b42ed5a1129e)（`exec` 后 IPC 清理，PR #48）；[`3563e5a`](https://github.com/suxinlan98/OS_proj7-dev/commit/3563e5ac7dd4e0af894b5597728fa92941e338c0)（依赖拓扑 Tier，PR #52）；[`dea90e2`](https://github.com/suxinlan98/OS_proj7-dev/commit/dea90e2a870a1c9d798b8fa1202cc7fec5dea876)（每进程 `mm_lock`，PR #90）；[`51f50f3`](https://github.com/suxinlan98/OS_proj7-dev/commit/51f50f3818929f15f97612ef92e5bb3e2e05ff82)（Console TX 背压，PR #89）；[`58a87ba`](https://github.com/suxinlan98/OS_proj7-dev/commit/58a87ba9e0c6a2eab6e41b8c493e11be2681d418)（内核锁序与 PLIC 修正，PR #84）。 |
| 林梓森 | 项目基线、双架构适配与构建/CI；LoongArch 启动、中断及硬件适配；`init` 服务监管与自愈；`AsyncCall` 与 `bcache`/文件系统异步路径；Web 控制台、8 步交互式图文导览与 Docker 集成。 | [`e5fcf65`](https://github.com/suxinlan98/OS_proj7-dev/commit/e5fcf65f8ca5d1de762113ed28eb7dd7c83f6f99)（仓库初始化与基线）；[`d8ba077`](https://github.com/suxinlan98/OS_proj7-dev/commit/d8ba077a8e0f8491d89e68a18e4efb811b3321bf)（LoongArch 副核启动）；[`5d52fa4`](https://github.com/suxinlan98/OS_proj7-dev/commit/5d52fa4920deb27726649de4e0ca7ecc1cd05de5)（`kexit` IPC 清理顺序）；[`1a2e5c5`](https://github.com/suxinlan98/OS_proj7-dev/commit/1a2e5c5abfaa425e63eb77f9544c8317d26126e2)（`init` 监督与退避，PR #29）；[`384be0f`](https://github.com/suxinlan98/OS_proj7-dev/commit/384be0f41255bf732492a754acd6ddb3d19d3c65)（AsyncCall 原语，PR #91）；PR [#92](https://github.com/suxinlan98/OS_proj7-dev/pull/92)/[#100](https://github.com/suxinlan98/OS_proj7-dev/pull/100)（Web 控制台、9 服务适配、8 步导览与 Docker 集成）。 |
| 苏莘岚 | 服务 Capability、设备与 IRQ 授权；VFS 与文件系统服务恢复及重挂载；IPC 自调用与服务生命周期测试；开发日志、设计方案、优势分析、AI 辅助说明及答辩 PPT 等项目文档。 | [`3cf7290`](https://github.com/suxinlan98/OS_proj7-dev/commit/3cf72905d48419decf7888bde52f9b0eb83be36b)（服务 Capability 与 IRQ 授权）；[`06b2904`](https://github.com/suxinlan98/OS_proj7-dev/commit/06b290446c2d0a093ef47e757f2706ccd8f15b5d)（VFS 客户端重启重挂）；[`f50f994`](https://github.com/suxinlan98/OS_proj7-dev/commit/f50f9948b2a23b8dbb01e927ef7dcabbb6ddbe08)（同步自调用拒绝，PR #80）；[`a7f8872`](https://github.com/suxinlan98/OS_proj7-dev/commit/a7f887237b6157e0e960abe4781fd52fc1565f2c)（ext2/FAT32 自动重挂，PR #81）；[`26e1b91`](https://github.com/suxinlan98/OS_proj7-dev/commit/26e1b913184096287cdf904a036c32ccf1de081e)（开发日志）、[`7100cc8`](https://github.com/suxinlan98/OS_proj7-dev/commit/7100cc85d4240886bf55a0472c1fa39ac389aab5)（系统设计方案）、[`f604000`](https://github.com/suxinlan98/OS_proj7-dev/commit/f60400075e2703cb9d904f1dd9b6b345c2d9aa1e)（答辩 PPT）。 |

### 4.3 协作特点

项目以共享 ABI 头文件和显式协议结构维系内核与用户态服务边界；开发成员各自闭环负责模块实现与测试，跨模块变更通过 PR 评审、集中代码审计与双架构 CI 回归统一把关。

## 第五章：比赛收获

1. **系统架构设计：** 把宏内核拆解为纯机制内核与 `init` 管理的九个用户态服务的过程，让我们真正体会到“机制与策略分离”的工程含义。从 VFS/文件系统 ABI 到 Capability、Grant 与拓扑层级，每一次拆分都需要先回答“谁持有权限、谁管理资源、失效后如何收敛”。

2. **系统可靠性：** 服务独立进程化后，进程退出、硬件清理、服务重启与文件系统一致性构成了一条完整链条。`init` 监管、IRQ/DMA 退出清理、VFS 代次失效、WAL 重放与脏位 `fsck` 让我们认识到，可靠性设计必须从正常路径延伸到完整的故障失效链路。

3. **双架构工程实践：** RISC-V64 与 LoongArch64 在副核启动、中断控制器、VirtIO 传输和 DMA 复位上的真实差异，推动我们建起清晰的 HAL、构建隔离和双架构 CI。真正跑通双架构，意味着要把细节落实到每一次中断响应与设备时序，而不只是两边都能编译通过。

4. **代码审计与工程化测试：** 多轮源码审计、问题分流与自动化故障注入测试帮团队提前暴露了大量隐蔽的并发竞态与资源泄漏。围绕真实缺陷补齐定向回归用例并接入双架构 CI，让后期大幅重构依然稳步收敛。

5. **AI 辅助开发：** AI 在方案枚举、代码草拟、排障分析和文档梳理上大幅提升了开发效率；但越往底层走，越需要团队成员牢牢把握架构边界、锁序语义与硬件约束，把 AI 用成趁手的工程放大器，由人做最终决策与验收。
