<p align="center">
  <img src="docs/assets/logo.svg" alt="胡闹 OS · HN-xv6" width="384" />
</p>

<div align="center">

<p>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/平台-RISC--V%2064%20%C2%B7%20LoongArch64-2563EB" alt="平台" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/文件系统-xv6fs%20%C2%B7%20ext2%20%C2%B7%20FAT32-0F766E" alt="文件系统" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/架构-纯机制微内核-D97706" alt="架构" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/开源协议-BSD--2--Clause-475569" alt="开源协议" /></a>
</p>

[项目简介](#项目简介) · [核心特性](#核心特性) · [系统架构](#系统架构) · [故障隔离与自愈](#故障隔离与自愈) · [性能对比](#性能对比) · [快速开始](#快速开始) · [文档导航](#文档导航)

</div>

---

## 项目简介

**HN-xv6** 是 **胡闹 OS** 战队（苏莘岚、林梓森、罗康予，指导教师：李丁丁）为 **2026 年全国大学生计算机系统能力大赛操作系统设计赛（中西部与华南区域赛）** 打造的纯机制微内核操作系统，对应赛题为 **AI 辅助的 xv6 微内核化重构**。

我们在 MIT `xv6-riscv rev5` 与 2026 北航扩展版基线（`xv6-vfs-hal`）的基础上，将 VFS、文件系统、块缓存与常规外设驱动完整迁出内核态，重构为独立运行、最小权限协作的用户态服务栈；内核收敛为进程调度、虚拟内存、能力化 IPC、陷阱与中断路由、硬件资源授权以及抽象 ELF 装载等基础机制。系统原生支持 **RISC-V 64** 与 **LoongArch64** 双架构，兼容 **xv6fs**、**ext2** 与 **FAT32** 三种文件系统，并配套双架构并发测试体系与宿主机实机 Web 演示控制台。

## 核心特性

- **纯机制内核边界**：VFS、三套文件系统、块缓存与串口/块设备驱动全部移入用户态；内核 C/ASM 源码减少 **23.6%**、代码段 `.text` 缩减约 **15%**，静态门禁（`check_repo.py`）对 8 类内核禁用符号与跨层 ABI 纯洁性持续把关。
- **能力化 IPC 与异步流水线**：Endpoint 权限按 `CAP_R` / `CAP_W` / `CAP_N` / `CAP_GRANT_*` 正交划分，单接收者与 `receiver_epoch` 防止服务重启后的旧代次串台；`topo_tier` 在内核态直接截断逆向同步阻塞调用，配合调用期 Memory Grant、进程内具名 Capability、`AsyncCall` 异步请求与每进程 `mm_lock` 支撑单线程服务并发协作。
- **进程级故障隔离与运行期自愈**：7 个常驻服务运行在各自独立地址空间中，由 `/boot/init` 从只读内存镜像（`initramfs`）监管重启与退避熔断。底层驱动崩溃后透明恢复，文件系统后端重启后自动重挂载并触发 WAL 重放或脏位 `fsck`；对 `vfsd` 自身重启则重建根卷并诚实失效旧会话句柄。
- **无 IOMMU 下的设备与 DMA 安全**：设备所有权与硬件 IRQ 按最小权限独占授予对应驱动；驱动异常退出时先由双架构 HAL 确认硬件 DMA 停机（RV64 VirtIO 复位 / LA64 PCI Bus Master 清除回读）再回收固定物理页，未确认停机时隔离物理页以防野 DMA；块驱动按不可伪造的卷 Badge 严格隔离分区访问。
- **双架构对称支持与实机演示**：同一套微内核与服务栈运行于 RISC-V 64 与 LoongArch64，完整支持 xv6fs（WAL 与孤儿回收）、ext2 与 FAT32（含 VFAT 长文件名），配套 28 项双架构并发验证目标与基于真实 QEMU PTY 的宿主机 Web 控制台（`web/`）。

## 系统架构

系统通过只读 `initramfs` 将 8 个核心服务 ELF 内嵌至 `/boot/*`，无需依赖磁盘即可完成自举与运行期原位重启。服务按严格单向层级组织：同步请求自上而下调用（`vfsd → 文件系统后端 / consoled → virtio_diskd / uartd`），异步就绪事件则通过非阻塞 `CAP_N` 通知向上传递。

| 层级 | 服务进程 | 职责说明 |
| :--- | :--- | :--- |
| 监管层（PID 1） | `init` | 启动装配、最小权限 Capability / 设备 / IRQ 授权、运行期健康监管与崩溃退避熔断 |
| VFS 层（Tier 110） | `vfsd` | 每进程 FD 表与 `cwd`、打开文件表、内存管道、挂载表、树形 `dcache`/`vnode` 缓存与 ELF 字节流装载 |
| 服务层（Tier 120） | `xv6fsd` / `ext2d` / `fat32d` | 三类独立文件系统后端，各自维护私有 `bcache`，分别支持 WAL 恢复或脏位自愈与离线 `fsck` |
| 服务层（Tier 120） | `consoled` | 零硬件特权的终端行规程服务（规范输入、回显与非阻塞输出背压） |
| 驱动层（Tier 130） | `virtio_diskd` | 架构无关的无缓存 VirtIO 块驱动，负责 MMIO/PCI 传输、固定 DMA 页与卷 Badge 分区隔离 |
| 驱动层（Tier 130） | `uartd` | 独占 16550A 串口 MMIO 与 `UART0_IRQ` 的中断驱动字节流服务 |

![微内核分层与服务拓扑](docs/assets/architecture.svg)

> 详细的服务职责、IPC 与 Capability 状态机、抽象 ELF 装载与双架构 HAL 设计，见 [系统架构说明](docs/architecture/README.md)；架构取舍与设计边界见 [优势与创新点分析](docs/innovation-analysis.md#5-架构取舍与设计边界)。

## 故障隔离与自愈

当任一常驻服务异常退出时，内核立即隔离故障进程、唤醒阻塞调用方并执行 IRQ 与硬件 DMA 静默清理；`init` 随后从只读 `/boot/*` 镜像原位拉起新实例，重新注入最小权限并在 `PING` 握手就绪后恢复业务，若短时间内连续崩溃则自动退避熔断。

![服务故障隔离与自愈流程](docs/assets/fault-recovery.svg)

## 性能对比

基于 2026-12-22 阶段基准测试（`7f7be24`），在相同宿主机与 QEMU 11.1.3（3 核）环境下对比重构前宏内核基线（`c4efc2f`）与微内核版本：结合双架构写时复制（COW）、同步 IPC 本地核直递与系统调用合并、独立 128 块 `bcache` 及 16 KiB 批量 I/O 等综合优化，RISC-V 64 与 LoongArch64 上的三类文件系统顺序读写和 `usertests -q` 综合回归耗时较基线整体提速 **2.3×–5.5×**；内核源码（C/ASM）减少 **23.6%**，双架构内核 `.text` 代码段缩减约 **15%**（RV64 15.4%、LA64 15.0%）。

![双架构量化性能对比](docs/assets/benchmark.svg)

> 完整测试环境、测量口径、静态体量对比与复现命令，见 [双架构量化性能基准报告](docs/benchmark.md)。

## 快速开始

### 1. 环境准备与 Web 控制台

本地开发可使用自检脚本确认双架构交叉工具链与 QEMU（`>= 7.2`，LoongArch64 推荐 `>= 8.2`；启动 Web 控制台需 Node.js `>= 20`），也可直接使用预装全部依赖的 [`Dockerfile`](Dockerfile)：

```bash
# 本地环境检查与宿主机 Web 控制台（支持 RV64 ↔ LA64 实机切换）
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

进入 xv6 shell 后，可以直接体验多文件系统挂载、离线 `fsck` 与全服务故障自愈：

```sh
mkdir /mnt
mount ext2 /mnt
ls /mnt
umount /mnt
fsck ext2
svcrecovertest
```

### 3. 自动化测试与验证

测试体系包含 13 套常规 QEMU 套件与 `xv6fsd` WAL 崩溃恢复测试，覆盖 RISC-V 64 与 LoongArch64 共 28 项并发回归目标，每场 QEMU 会话均运行在独立临时 `fs.img` 副本上：

```bash
python3 .github/scripts/check_repo.py          # 链接检查、ABI 纯洁性与内核符号门禁
make test-parallel SUITES="microkernel fsck"   # 并发运行指定双架构套件
make verify-all                                # 环境检查、双架构构建、门禁与全量回归
```

> 全部 28 项双架构套件明细与单架构调试方式见 [测试与验证指南](tests/README.md)，里程碑双架构 CI 与本地验证记录见 [项目开发日志（第三章）](docs/development-log.md#第三章阶段性测试情况)。

## 仓库结构

```text
.
├── src/
│   ├── kernel/         # 纯机制微内核（core/ ipc/ mm/ dev/ include/ arch/{riscv,loongarch}/）
│   ├── abi/            # 平台无关跨层协议头（blk / console / exec / fs / proc_hook / uart / vfs）
│   ├── include/        # 用户态共享文件系统与 FD 头文件
│   ├── user/           # 运行时库（lib/）、核心服务（srv/）、命令工具（bin/）与测例（tests/）
│   ├── tests/          # 测试脚本与示例程序（cmds.sh、hello.c）
│   └── mkfs/           # xv6fs / FAT32 / initramfs 镜像打包工具
├── tests/              # 双架构测试套件、并发调度器（runner/）与测试指南
├── web/                # 宿主机实机 Web 演示控制台（前端 UI、QEMU PTY 桥接、IPC 机制实验与图文导览）
├── docs/               # 系统设计方案、开发日志、架构与基准文档、AI Prompt 归档及答辩材料
├── .github/            # 双架构 CI 工作流与静态门禁脚本（check_repo.py）
├── Dockerfile          # Ubuntu 24.04 双架构参考开发镜像
└── Makefile            # 顶层双架构并发测试与全量验证入口
```

## 文档导航

完整分类索引见 [文档中心](docs/README.md)。常用文档入口：

| 文档 | 内容说明 |
| :--- | :--- |
| [系统设计方案](docs/design/design-proposal.md) | 完整的架构设计、IPC/Capability、异步机制、故障恢复与双架构适配方案（[Word 版](docs/design/design-proposal-v0.3.docx)） |
| [系统架构说明](docs/architecture/README.md) | 微内核分层拓扑、能力状态机、硬件 DMA 静默、服务监管自愈与演进方向 |
| [项目开发日志](docs/development-log.md) | 六阶段重构路线、关键技术难题排障、阶段测试与团队协作记录 |
| [优势与创新点分析](docs/innovation-analysis.md) | 五项核心设计特点、三项工程落地与架构实现差异分析 |
| [量化性能基准](docs/benchmark.md) | 双架构宏内核 vs 微内核端到端性能对比、内核体量变化与复现步骤 |
| [AI 辅助开发说明](docs/ai-assisted-development.md) | AI 协作模式、工具使用、人工审查机制与典型开发案例（附 [Prompt 归档](docs/AI_prompts/README.md)） |
| [Web 控制台方案](docs/web-console.md) | 双架构实机交互控制台、10 进程（`init` + 9 服务）故障自愈与熔断、IPC 机制实验及交互式图文导览设计 |
| [测试与验证指南](tests/README.md) | 28 项双架构测试套件说明、并发调度参数与静态门禁 |
| [答辩 PPT](docs/presentation/汇报PPT.pptx) | 区域赛项目汇报演示文稿 |
| [开源合规清单](docs/compliance.md) | 开源协议体系、上游基线锚点与逐文件第三方来源（另见 [协作规范](AGENTS.md)） |

---

## 许可证与合规说明

原始 MIT `xv6-riscv rev5` 源码保留 MIT License（见 [`src/LICENSE`](src/LICENSE)）；本队（`OS_proj7-dev`）及 2026 北航扩展版基线（[`xv6-vfs-hal`](https://gitlab.eduxiji.net/educg-group-48534-3136859/T2026100069911110-2748)）新增代码采用 **BSD-2-Clause License**（见 [`LICENSE`](LICENSE)）；LoongArch64 初始移植参考 [`xv6-loongarch-exp`](https://github.com/SKT-CPUOS/xv6-loongarch-exp)；赛题官方 VFS 测试用例源自 [`yanjun-wen/xv6-extend-vfs`](https://github.com/yanjun-wen/xv6-extend-vfs)（`GPL-3.0-only`，独立用户态测试源码，见 [`LICENSES/GPL-3.0-only.txt`](LICENSES/GPL-3.0-only.txt) 与 [`tests/VFS_TESTS_PIN.txt`](tests/VFS_TESTS_PIN.txt)）。自撰技术文档与图示遵循 **CC-BY-SA 4.0**。逐文件来源与完整声明见 [`NOTICE`](NOTICE) 与 [`docs/compliance.md`](docs/compliance.md)。

项目在开发过程中借助 AI 工具辅助架构调研、代码实现、排障分析与文档整理，所有关键设计与合入改动均由团队审查验收，核心提示词记录归档于 [`docs/AI_prompts/`](docs/AI_prompts/README.md)。
