<p align="center">
  <img src="docs/assets/logo.svg" alt="胡闹 OS · HN-xv6" width="384" />
</p>

<div align="center">

<p>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/平台-RISC--V%2064%20%C2%B7%20LoongArch64-2563EB" alt="平台" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/文件系统-xv6fs%20%C2%B7%20ext2%20%C2%B7%20FAT32-0F766E" alt="文件系统" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/架构-纯机制微内核%20·%209%20服务-D97706" alt="架构" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/开源协议-BSD--2--Clause-475569" alt="开源协议" /></a>
</p>

[项目简介](#项目简介) · [核心特性](#核心特性) · [系统架构](#系统架构) · [故障隔离与自愈](#故障隔离与自愈) · [性能对比](#性能对比) · [快速开始](#快速开始) · [文档导航](#文档导航)

</div>

---

## 项目简介

**HN-xv6** 是 **胡闹 OS** 战队（苏莘岚、林梓森、罗康予，指导教师：李丁丁）为 **2026 年全国大学生计算机系统能力大赛操作系统设计赛（中西部与华南区域赛）** 打造的纯机制微内核操作系统，对应赛题为 **AI 辅助的 xv6 微内核化重构**。

我们在 MIT `xv6-riscv rev5` 与 2026 北航扩展版基线（`xv6-vfs-hal`）的基础上，将 POSIX 进程管理、定时器多路复用、VFS、三套文件系统、块缓存与常规外设驱动完整迁出内核态，重构为由单根监管进程 `init`（PID 1）驱动的 **9 个独立、最小权限用户态常驻服务**；内核彻底收敛为调度、虚存与 COW、能力化纯 IPC 与动态 `kpool`、陷阱与中断路由、单目标时钟截止期通知、逻辑设备授权与硬件 DMA 静默等基础机制（45 个系统调用由 64 位 `syscall_mask` 统一入口门控，零向上 IPC 回调）。系统原生支持 **RISC-V 64** 与 **LoongArch64** 双架构，兼容 **xv6fs**、**ext2** 与 **FAT32** 三种文件系统，并配套 28 项双架构并发回归体系与宿主机实机 Web 演示控制台。

## 核心特性

- **纯机制内核与 9/9 静态符号门禁**：进程管理、ELF 装载、CPIO 引导解析、定时器多路复用、VFS、三套文件系统、块缓存与串口/块设备驱动全部迁入用户态；内核仅嵌入唯一 PID 1 `init`（由 `init` 自身 `.rodata` 内嵌 9 服务 `services.cpio` 用户态冷装载），内核 C/ASM 源码减至 **37 文件 · 10,090 LOC**（较基线 `-7.3%`），静态门禁（`check_repo.py`）对全部 **9 类**内核禁用符号（RV64 341 / LA64 347 符号均 0 违规）与跨层 ABI 纯洁性持续把关。
- **能力化 IPC、动态池化与单线程异步流水线**：Endpoint 权限按 `CAP_R` / `CAP_W` / `CAP_N` / `CAP_GRANT_*` 正交划分（严格仅表达端点通信权利），单接收者与 `receiver_epoch` 隔绝旧实例串台；`topo_tier` 预启动单调定级并在内核态直接截断逆向/同层同步调用（`EIPC_TOPO`），配合调用期 Memory Grant、进程内具名 Capability、4 KiB 分块动态 `kpool`（含 `chunk 0` 静态 OOM 保底槽）、一等完成门铃 `IPC_TAG_ASYNC` 的 `AsyncCall`（`ipc_acall` / `ipc_areap`）与每进程 `mm_lock` 支撑单线程服务高并发异步协作。
- **进程级故障隔离与全链路诚实自愈**：9 个常驻服务运行在各自独立地址空间中；`init` 与 `procd` 受内核 `kkill()` 防杀保护构成最小用户态控制面 TCB，其余 8 个可重启服务由纯事件驱动 `init` 从内置只读 `services.cpio` 冷装配重启、异步 `SVC_PROBING` 探活与 5 秒窗线性退避熔断。`timerd` 支持 0-tick 立即自愈，底层驱动崩溃后透明恢复，三类文件系统后端崩溃后经统一异步事务路径自动重挂载并触发 WAL 重放或脏位 `fsck`；`vfsd` 自身重启则重建根卷并诚实失效旧会话句柄。
- **无 IOMMU 下的逻辑设备隔离与 DMA 静默**：零原始物理地址暴露给用户态，设备所有权（`dev_mask`）、逻辑 `(dev_id, region)` `dev_map` / `dev_ctl`（含 LoongArch 启动期 `la_pci_init` 页对齐 BAR 分配与只读单 Function ECAM 页）及硬件 IRQ 按最小权限独占授予；驱动异常退出前由双架构 HAL 确认硬件 DMA 停机（RV64 VirtIO 复位 / LA64 PCI Bus Master 清除回读），若静默失败则在设备授权层永久熔断故障设备以防野 DMA；块驱动按不可伪造的 64 位 `BLK_SLICE_BADGE` 严格隔离逻辑磁盘切片。
- **双架构对称支持与实机 Web 控制台**：同一套微内核与 9 服务栈运行于 RISC-V 64 与 LoongArch64，完整支持 xv6fs（WAL 与孤儿回收）、ext2 与 FAT32（含 VFAT 长文件名），通过全部 **28/28 项双架构并发回归**，并配套基于真实 QEMU PTY 的宿主机 Web 控制台（`web/`，支持 1–8 核 SMP 切换、8 步交互式图文导览、全 8 服务雪崩自愈与 `/ipcdemo` 机制实验）。

## 系统架构

内核仅自举唯一根监管进程 `init`（PID 1），9 个剥离符号后的常驻服务打包为只读 `services.cpio` 嵌入 `init` `.rodata`，无需依赖磁盘即可完成冷启动与运行期原位重启。服务按严格单向无环层级（DAG）组织：同步与异步请求自上而下发起，硬件就绪与退出事件通过非阻塞异步通知向上传递。

| 层级 | 进程 | 职责说明 |
| :--- | :--- | :--- |
| 监管层（PID 1） | `init` | 不可杀根监管者：内嵌 9 服务 `services.cpio` 冷装配、每进程 `proc_priv` / Capability 最小权限授权、事件驱动健康监管与退避熔断、只读服务目录（`CAP_NAME_SRVD`） |
| 进程层（Tier 105） | `procd` | 不可杀用户态 TCB：POSIX 用户进程树、`fork` / `proc_fork_cfg` 原子 `FROZEN` 装配、`wait` / `wait_nohang`、`kill`、`proclist` 与基于 `point_of_no_return` 的流式 ELF64 装载 |
| VFS 层（Tier 110） | `vfsd` | 4 KiB 页分块池化每进程 FD 表与 `cwd`、打开文件表、内存管道、挂载表、树形 `dcache`/`vnode` 缓存、`ETXTBSY` 写执行互斥与统一异步事务挂载恢复 |
| 服务层（Tier 120） | `xv6fsd` / `ext2d` / `fat32d` | 三类独立文件系统后端，各自维护私有 O(1) 哈希 `bcache` 与异步写流水线，分别支持 WAL 恢复或脏位自愈与离线 `fsck` |
| 服务层（Tier 120） | `consoled` | 零硬件特权、零反向能力的终端行规程服务（规范输入、回显与非阻塞输出背压） |
| 驱动层（Tier 130） | `virtio_diskd` | 架构无关无缓存 VirtIO 块驱动，经 `devinfo`/`dev_map`/`dev_ctl` 适配 MMIO/PCI、固定 DMA 页（`pmem_alloc`）与 64 位切片 `BLK_SLICE_BADGE` 隔离 |
| 驱动层（Tier 130） | `uartd` | 独占 16550A 串口逻辑 MMIO 与 `UART0_IRQ` 的中断驱动字节流服务（4 KiB TX 环低水位通知） |
| 叶子层（Tier 135） | `timerd` | 独占 `SYS_timer_ctl` 的用户态定时器多路复用服务（32 槽静态 OOM 保底 + `sbrk` 动态最小堆），承载 `pause()` 与 `init` 监管退避定时 |

![微内核分层与服务拓扑](docs/assets/architecture.svg)

> 详细的服务职责、IPC 与 Capability 状态机、流式 ELF64 装载与双架构 HAL 设计，见 [系统架构说明](docs/architecture/README.md)；架构取舍与设计边界见 [优势与创新点分析](docs/innovation-analysis.md#5-架构取舍与设计边界)。

## 故障隔离与自愈

当任一可重启常驻服务异常退出时，内核立即隔离故障进程、唤醒阻塞/异步调用方并按序执行 IRQ 回收与硬件 DMA 静默清理；事件驱动的 `init` 经 `proc_reap()` 获知退出后，从内置只读 `services.cpio` 冷装配新实例、重新注入最小权限与 `proc_priv`，经非阻塞 `SVC_PROBING` `PING` 握手就绪后恢复业务，短时间连续崩溃则经 `timerd` 线性退避后自动熔断。

![服务故障隔离与自愈流程](docs/assets/fault-recovery.svg)

## 性能对比

为避免将与微内核无关的独立优化混同为架构收益，仓库在相同宿主机（i7-13700HX）与 QEMU 11.1（`-smp 3`，相同 `-O` 编译选项与独立磁盘副本 3 轮中位数）下建立**三路控制变量对照**：（1）重构前宏内核起点（`c4efc2f`）、（2）在 `c4efc2f` 上仅回移植 ASID、COW、64 位拷贝、无锁 `killed()` / 调度 + IPI 与 2 KiB 单次唤醒管道并完整通过 `usertests -q` 的**公平对齐宏内核（`macro-ctrl`）**、（3）当前 **9 服务纯机制微内核**。

- **控制变量公平对照下的真实微内核隔离税（`microbench tax`，`getpid` ≈ 1.0× 校准）**：在剥离独立优化混杂后，9 服务隔离带来的跨地址空间开销清晰可量化——冷启动冷装配 9 服务仅增加 **`+23 / +31 ms`（`1.22× / 1.36×`）**，1 跳 `vfsd` / POSIX `pipe` 为 **`3.2×–4.2×`**，用户态 `procd` 进程生命周期（空 `fork` / COW `fork` / 流式 `exec`）为 **`2.3×–4.8×`**，`512 B` 细粒度 `vfsbench` 为 **`1.86×–2.51×`**；而在 100% 命中 `bcache` 的热点读上，随 I/O 块大小从 `64 B` 扩至 `16 KiB`，隔离税由 `5.95× / 7.21×` 单调收敛至 **`1.70× / 2.45×`**（保留 **41%–59%** 对齐宏内核带宽），3 跳冷盘大块读收敛至 **`~2.0×`**。
- **叠加系统级协同优化后的端到端工程收益**：结合本地核 IPC 直移交（**24.2 / 39.9 µs**）、Memory Grant（峰值 **1,075 / 660 MiB/s**）、`AsyncCall` 流水线（**2.8×**）、O(1) 哈希 `bcache` 多块异步写与树形 `dcache`，最终系统不仅完全摊销了微内核税，相对未优化的重构起点 `c4efc2f` 在三类文件系统 `vfsbench` 与 `usertests -q` 上取得 **2.7×–6.3×** 端到端净提速，同时达成内核源码减至 **37 文件 · 10,090 LOC（`-7.3%`）**、**9/9 类禁用符号 0 违规**、核心三服务 **1.9–4.2 ms（0 tick）** 单点自愈、6 服务并发雪崩 **126.8 / 213.5 ms** 恢复与 4 核 IPC **3.15×（LA64）/ 2.34×（RV64）** 多核扩展。

![双架构三路量化性能对比](docs/assets/benchmark.svg)

> 完整三路控制变量对照（`macro-raw` / `macro-ctrl` / 微内核）、六维微基准数据、5 张专题图表（含 `bench-tax.svg` 真实微内核税与粒度收敛）及复现命令，见 [双架构量化性能基准报告](docs/benchmark.md)。

## 快速开始

### 1. 环境准备与 Web 控制台

本地开发可使用自检脚本确认双架构交叉工具链与 QEMU（`>= 7.2`，LoongArch64 推荐 `>= 8.2`；启动 Web 控制台需 Node.js `>= 20`），也可直接使用预装全部依赖的 [`Dockerfile`](Dockerfile)：

```bash
# 本地环境检查与宿主机 Web 控制台（支持 RV64 ↔ LA64 与 1-8 核 SMP 实机切换）
bash tests/check_env.sh
make web                                                      # 浏览器打开 http://127.0.0.1:4173

# 或使用 Docker 开箱即用环境（Windows / macOS / Linux 通用）
docker build -t xv6-microkernel .
docker run --rm -it xv6-microkernel                           # 进入交互开发终端
docker run --rm -p 4173:4173 xv6-microkernel make web         # 启动 Web 控制台，访问 http://localhost:4173
```

### 2. 双架构构建与交互运行

编译产物按架构隔离输出至 `build/riscv/` 与 `build/loongarch/`，进入 QEMU 后按 `Ctrl-A X` 退出：

```bash
# RISC-V 64（默认）
make -C src ARCH=riscv kernel/kernel fs.img
make -C src ARCH=riscv CPUS=3 qemu

# LoongArch64
make -C src ARCH=loongarch kernel/kernel fs.img
make -C src ARCH=loongarch CPUS=3 qemu
```

进入 xv6 shell 后，可以直接体验服务目录查询、多文件系统挂载、离线 `fsck`、IPC 机制实验与全服务故障自愈：

```sh
ps
mkdir /mnt
mount ext2 /mnt
ls /mnt
umount /mnt
fsck ext2
ipcdemo
microbench ipc
microbench tax
svcrecovertest
```

### 3. 自动化测试与验证

测试体系包含 13 套常规 QEMU 套件与 `xv6fsd` WAL 崩溃恢复测试，覆盖 RISC-V 64 与 LoongArch64 共 **28 项并发回归目标**（2026-12-27 主线 `d1df3cb` 全量 **28/28 PASS**，耗时 133.8 s），每场 QEMU 会话均运行在独立临时 `fs.img` 副本上：

```bash
python3 .github/scripts/check_repo.py          # 链接检查、ABI 纯洁性与 9/9 内核符号门禁
make test-parallel SUITES="microkernel fsck"   # 并发运行指定双架构套件
make verify-all                                # 环境检查、双架构构建、门禁与全量 28 项回归
```

> 全部 28 项双架构套件明细与单架构调试方式见 [测试与验证指南](tests/README.md)，全量双架构验证记录见 [项目开发日志（第三章）](docs/development-log.md#第三章阶段性测试情况)。

## 仓库结构

```text
.
├── src/
│   ├── kernel/         # 纯机制微内核（core/ ipc/ mm/ dev/ include/ arch/{riscv,loongarch}/）
│   ├── abi/            # 平台无关跨层协议头（blk / console / fs / pm / srv / timer / uart / vfs）
│   ├── include/        # 用户态共享文件系统与 FD 头文件
│   ├── user/           # 运行时库（lib/）、9+1 核心服务（srv/）、命令工具（bin/）与测例（tests/）
│   ├── tests/          # 测试脚本与示例程序（cmds.sh、hello.c）
│   └── mkfs/           # xv6fs / FAT32 / services.cpio 镜像打包工具
├── tests/              # 28 项双架构测试套件、并发调度器（runner/）与测试指南
├── web/                # 宿主机实机 Web 演示控制台（前端 UI、QEMU PTY 桥接、IPC 实验与 8 步图文导览）
├── docs/               # 系统设计方案、开发日志、架构与基准文档、AI Prompt 归档及答辩材料
├── .github/            # 双架构 CI 工作流与静态门禁脚本（check_repo.py）
├── Dockerfile          # Ubuntu 24.04 双架构参考开发镜像
└── Makefile            # 顶层双架构并发测试、Web 控制台与全量验证入口
```

## 文档导航

完整分类索引见 [文档中心](docs/README.md)。常用文档入口：

| 文档 | 内容说明 |
| :--- | :--- |
| [系统设计方案](docs/design/design-proposal.md) | 完整的架构设计、IPC/Capability、异步机制、9 服务故障恢复与双架构适配方案（[Word 版](docs/design/design-proposal.docx)） |
| [系统架构说明](docs/architecture/README.md) | 9 服务微内核分层拓扑、能力状态机、逻辑设备授权与 DMA 静默、服务监管自愈与演进方向 |
| [项目开发日志](docs/development-log.md) | 全周期重构路线、关键技术难题排障、28/28 双架构回归测试记录及团队协作 |
| [优势与创新点分析](docs/innovation-analysis.md) | 五项核心设计特点、三项工程贡献、源码锚点与架构取舍分析 |
| [量化性能基准](docs/benchmark.md) | 双架构三路控制变量对照（原始基线 / 对齐宏内核 / 微内核）、真实隔离税拆解、六维微基准与复现步骤 |
| [AI 辅助开发说明](docs/ai-assisted-development.md) | AI 协作模式、工具统计（47 份关键归档）、人工审查机制与典型案例（附 [Prompt 归档](docs/AI_prompts/README.md)） |
| [Web 控制台方案](docs/web-console.md) | 双架构实机交互控制台、10 进程（`init` + 9 服务）故障自愈与熔断、IPC 实验及 8 步图文导览设计 |
| [测试与验证指南](tests/README.md) | 28 项双架构测试套件说明、并发调度参数与 9/9 静态门禁 |
| [答辩 PPT](docs/presentation/汇报PPT.pptx) | 区域赛项目汇报演示文稿 |
| [开源合规清单](docs/compliance.md) | 开源协议体系、上游基线锚点与逐文件第三方来源（另见 [协作规范](AGENTS.md)） |

---

## 许可证与合规说明

原始 MIT `xv6-riscv rev5` 源码保留 MIT License（见 [`src/LICENSE`](src/LICENSE)）；本队（`OS_proj7-dev`）及 2026 北航扩展版基线（[`xv6-vfs-hal`](https://gitlab.eduxiji.net/educg-group-48534-3136859/T2026100069911110-2748)）新增代码采用 **BSD-2-Clause License**（见 [`LICENSE`](LICENSE)）；LoongArch64 初始移植参考 [`xv6-loongarch-exp`](https://github.com/SKT-CPUOS/xv6-loongarch-exp)；赛题官方 VFS 测试用例源自 [`yanjun-wen/xv6-extend-vfs`](https://github.com/yanjun-wen/xv6-extend-vfs)（`GPL-3.0-only`，独立用户态测试源码，见 [`LICENSES/GPL-3.0-only.txt`](LICENSES/GPL-3.0-only.txt) 与 [`tests/VFS_TESTS_PIN.txt`](tests/VFS_TESTS_PIN.txt)）。自撰技术文档与图示遵循 **CC-BY-SA 4.0**。逐文件来源与完整声明见 [`NOTICE`](NOTICE) 与 [`docs/compliance.md`](docs/compliance.md)。

项目在开发过程中借助 AI 工具辅助架构调研、代码实现、排障分析与文档整理，所有关键设计与合入改动均由团队审查验收，核心提示词记录归档于 [`docs/AI_prompts/`](docs/AI_prompts/README.md)。
