<div align="center">

# HN-xv6

面向 **RISC-V 64** 与 **LoongArch64** 双架构的 xv6 纯机制微内核操作系统

<p>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/平台-RISC--V%2064%20%C2%B7%20LoongArch64-2563EB" alt="平台" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/文件系统-xv6fs%20%C2%B7%20ext2%20%C2%B7%20FAT32-0F766E" alt="文件系统" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/架构-纯机制微内核-D97706" alt="架构" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/开源协议-BSD--2--Clause-475569" alt="开源协议" /></a>
</p>

[项目简介](#项目简介) · [系统架构](#系统架构) · [故障自愈](#故障隔离与自愈) · [性能基准](#双架构性能概览) · [快速开始](#快速开始) · [文档导航](#文档导航)

</div>

---

## 项目简介

本项目参加 **2026 年全国大学生计算机系统能力大赛操作系统设计赛（中西部与华南区域赛）**，赛题为 **AI 辅助的 xv6 微内核化重构**。

项目基于 MIT `xv6-riscv rev5` 与 2026 北航扩展版基线（`xv6-vfs-hal`），将 VFS、文件系统、块缓存和常规外设驱动等业务迁移至用户态服务。内核保留进程调度、虚拟内存管理、IPC 与 Capability、陷阱和中断处理、硬件资源授权与受控设备映射，以及 ELF/initramfs 装载等基础机制。项目面向 RISC-V 64 与 LoongArch64 双架构，支持 xv6fs、ext2 与 FAT32，并实现进程级故障隔离与运行期恢复。

## 核心亮点

- **用户态服务化迁移与内核边界**：文件系统、VFS、块缓存与常规外设驱动的业务实现已迁移至用户态；内核保留进程调度、虚拟内存管理、IPC、Capability、陷阱与中断路由、硬件资源授权、受控设备映射及 ELF/initramfs 装载等基础机制。据 `docs/benchmark.md` 的历史基准对比（`c4efc2f` vs `7f7be24`，2026-12-22），内核代码段精简约 **15%**、源码减少约 **23.6%**；自动化符号门禁检查 8 类指定的文件系统、块缓存和常规驱动相关禁用符号，辅助确认这些业务实现未残留在内核中。该静态门禁不证明不存在任何设备或文件系统相关基础设施，也不能证明不存在间接耦合。
- **进程级故障隔离与运行期恢复**：7 个常驻服务运行在各自独立的地址空间中。对于与故障服务无依赖关系且自身资源状态允许的路径，系统可以继续运行；依赖故障服务的在途请求可能失败，旧 FD、目录句柄和 cwd 按相应失效规则处理。`init` 根据服务监督与退避策略尝试重启故障服务，并按具体服务类型执行相应恢复流程，例如挂载恢复、xv6fs WAL 恢复或 ext2/FAT32 dirty-bit 自愈。服务恢复不提供进程检查点，也不保证旧会话和旧句柄透明回放；重复崩溃可触发退避和熔断机制。
- **历史基准中的端到端性能表现**：通过双架构写时复制（COW）、同步 IPC 本地核直递与系统调用合并、各文件系统独立块缓存以及 16 KiB 批量 I/O，在保持完整隔离边界的同时，历史基准对比显示双架构文件读写与综合回归较重构前宏内核基线 `c4efc2f` 提速 **2.3×–5.5×**（微内核侧报告版本 `7f7be24`，2026-12-22，不代表最新主线重新实测）。
- **服务依赖与设备资源的安全边界**：系统基于最小权限 Capability、Endpoint 的 `CAP_R` 单接收者规则、`receiver_epoch` 接收者代际标记，以及 `topo_tier` 对当前服务模型中选定同步 IPC 调用方向的约束，拒绝该模型中不允许的同步调用方向；异步非阻塞通知路径不属于该同步方向检查。该机制有助于控制服务依赖关系和循环等待风险，但不构成对任意 IPC 调用图无环或全局无死锁的证明。无 IOMMU 环境下，驱动异常退出时，系统按资源状态执行 IRQ 清理和 DMA quiesce，只有确认设备不再访问相关内存且不存在其他活动 DMA 映射后，才释放相应映射和页面；无法确认安全或仍存在其他活动 DMA 映射时隔离相关页面。DMA quiesce 不等于所有在途 I/O 已完成或数据已经持久化。块驱动按不可伪造卷标识防止分区越界访问。
- **双架构对称支持与高覆盖测试体系**：同一套架构与服务栈原生运行于 **RISC-V 64** 与 **LoongArch64**，完整支持 **xv6fs（日志恢复）**、**ext2** 与 **FAT32（长文件名）**；`tests/` 提供 13 个测试套件目录与由 `src/test-xv6.py` 驱动的 `crash` 套件，按 14 类、双架构计算共 28 个测试目标，具体入口与执行范围见测试指南。

---

## 系统架构

系统通过只读内存镜像嵌入 8 个核心服务程序（`init` 与 7 个常驻服务）。在当前服务模型中，同步调用受拓扑约束向下，异步就绪事件仅以非阻塞通知向上传递；内核通过最小权限 Capability、`CAP_R` 单接收者规则、`receiver_epoch` 与 `topo_tier` 约束选定的同步 IPC 调用方向，拒绝不允许的同步调用方向。异步非阻塞通知路径不属于该同步方向检查，该机制不构成对任意 IPC 调用图无环或全局无死锁的证明。

**Guest 与宿主机边界**：Guest 侧由 xv6 内核、`init` 和 7 个常驻用户态服务（`uartd`、`consoled`、`virtio_diskd`、`xv6fsd`、`ext2d`、`fat32d`、`vfsd`）组成；仓库中的 `web/` 是宿主机侧 Web/QEMU PTY 演示工具，其前端、Node 服务及 `web/public/audio/` 离线语音资产不属于 Guest 内核或七个常驻服务。

![微内核分层与服务拓扑](docs/assets/architecture.svg)

> 各服务详细职责、IPC 能力状态机、抽象 ELF 流装载与双架构硬件抽象设计，见 **[系统架构文档](docs/architecture/README.md)**。

---

## 故障隔离与自愈

常驻服务发生异常退出时，内核隔离故障，并按具体服务资源情况执行 IRQ 清理和 DMA quiesce：只有确认设备不再访问相关内存且不存在其他活动 DMA 映射后，才释放相应映射和页面；无法确认安全或仍存在其他活动 DMA 映射时隔离相关页面。DMA quiesce 不等于所有在途 I/O 已完成或数据已经持久化。`init` 依据服务监督与退避策略尝试从只读内存镜像拉起新实例，并按服务类型执行不同恢复流程，例如挂载恢复、xv6fs WAL 恢复或 ext2/FAT32 dirty-bit 自愈；具体流程取决于故障服务类型，并非所有服务都执行上述操作。服务恢复不提供进程检查点，也不保证旧 FD、目录句柄和 cwd 透明恢复。若服务在短时间内反复崩溃，则触发退避与熔断。

![服务故障隔离与自愈流程](docs/assets/fault-recovery.svg)

---

## 双架构性能概览

在相同宿主机与 QEMU 11.1.3（3 核）环境下，仓库记录了一组历史时点性能对比：宏内核基线为 `c4efc2f`，微内核报告版本为 `7f7be24`（测量时间 2026-12-22）。该对比覆盖三类文件系统的顺序读写与 `usertests -q` 综合负载在 RISC-V 64 与 LoongArch64 上的数据；它是历史报告结果，不代表最新 `origin/main` 的重新实测。

![双架构量化性能对比](docs/assets/benchmark.svg)

> 完整测试环境、静态体量对比、guest ticks 明细、IPC 与服务自愈专项耗时及复现步骤，见 **[双架构量化性能基准报告](docs/benchmark.md)**。

---

## 快速开始

### 1. 环境准备

本地开发可通过自检脚本核对双架构交叉工具链与 QEMU（`>= 7.2`，LoongArch64 推荐 `>= 8.2`），如需运行宿主机侧 Web 演示控制台（基于 QEMU PTY）还需 Node.js `>= 20`；或直接使用预装全部依赖的 [`Dockerfile`](Dockerfile)：

```bash
# 本地环境检查与宿主机侧 Web 演示控制台启动
bash tests/check_env.sh
make web                                                      # 本地启动宿主机侧 Web 演示控制台（http://127.0.0.1:4173，支持 RV64 ↔ LA64 切换）

# 或使用 Docker 开箱即用环境（Windows / macOS / Linux 通用，已预构建双架构镜像与宿主机侧 Web 演示工具）
docker build -t xv6-microkernel .
docker run --rm -it xv6-microkernel                           # 进入交互开发终端
docker run --rm -p 4173:4173 xv6-microkernel make web         # 启动宿主机侧 Web 演示控制台，浏览器打开 http://localhost:4173
```

### 2. 双架构构建与交互运行

编译产物按架构隔离输出至 `build/riscv/` 与 `build/loongarch/`，启动 QEMU 后按 `Ctrl-A X` 退出：

```bash
# RISC-V 64（默认）
make -C src ARCH=riscv kernel/kernel fs.img
make -C src ARCH=riscv CPUS=3 qemu

# LoongArch64
make -C src ARCH=loongarch kernel/kernel fs.img
make -C src ARCH=loongarch CPUS=3 qemu
```

进入 xv6 shell 后，可直接体验多文件系统挂载、离线一致性检查与全服务崩溃自愈：

```sh
mkdir /mnt
mount ext2 /mnt
ls /mnt
umount /mnt
fsck ext2
svcrecovertest
```

### 3. 自动化回归验证

```bash
python3 .github/scripts/check_repo.py          # 静态链接、ABI 纯洁性与内核符号门禁
make test-parallel SUITES="microkernel fsck"   # 并发运行指定双架构套件
make verify-all                                # 触发全量 28 项双架构回归目标
```

> 说明：`tests/` 目录下有 13 个测试套件目录，`crash` 由 `src/test-xv6.py` 驱动；按 14 类、双架构计算共有 28 个测试目标，具体测试入口和套件范围以 **[测试与验证指南](tests/README.md)** 为准。测试目标数量不代表当前 HEAD 已全部执行并通过；`docs/development-log.md` 记录的阶段性 CI/本地验证对应历史提交 `0346778`，不代表最新主线的完整回归。

---

## 仓库结构

```text
.
├── src/
│   ├── kernel/         # 纯机制微内核（core/ ipc/ mm/ dev/ include/ arch/{riscv,loongarch}/）
│   ├── abi/            # 平台无关跨层协议头（blk / console / exec / fs / proc_hook / uart / vfs）
│   ├── include/        # 用户态共享文件系统与 FD 头文件
│   ├── user/           # 运行时库（lib/）、核心服务（srv/）、命令工具（bin/）与用户态测例（tests/）
│   ├── tests/          # 测试用命令脚本与示例文件（cmds.sh、hello.c）
│   └── mkfs/           # xv6fs / FAT32 / initramfs 镜像打包工具
├── tests/              # 13 个测试套件目录、并发调度器（runner/）与 tests/README.md；crash 由 src/test-xv6.py 驱动
├── web/                # 宿主机侧 Web/QEMU PTY 演示工具（前端、Node 服务与离线语音素材）
├── docs/               # 文档中心入口 docs/README.md 与分类文档、官方材料、图示素材
├── .github/            # 双架构 CI 工作流与静态门禁（check_repo.py）
├── Dockerfile          # Ubuntu 24.04 双架构参考开发镜像
└── Makefile            # 顶层双架构并发测试与全量验证入口
```

## 文档导航

完整分类索引、文档状态、版本锚点和竞赛提交材料映射见 **[查看完整文档中心](docs/README.md)**。

### 竞赛核心材料

| 文档 | 指向文件 | 内容说明 |
| :--- | :--- | :--- |
| [系统设计方案](docs/design/design-proposal.md) | `docs/design/design-proposal.md` | 项目背景、系统框架和核心机制设计 |
| [项目开发日志](docs/development-log.md) | `docs/development-log.md` | 开发阶段、重要进展、问题解决和团队协作 |
| [优势与创新点分析](docs/innovation-analysis.md) | `docs/innovation-analysis.md` | 项目差异化特点、工程贡献和证据边界 |
| [AI 辅助开发说明](docs/ai-assisted-development.md) | `docs/ai-assisted-development.md` | AI 工具使用环节、人工审查和典型案例 |
| [答辩 PPT](docs/presentation/汇报PPT.pptx) | `docs/presentation/汇报PPT.pptx` | 项目答辩和演示材料 |

### 工程参考

| 文档 | 指向文件 | 内容说明 |
| :--- | :--- | :--- |
| [系统架构说明](docs/architecture/README.md) | `docs/architecture/README.md` | 微内核拓扑、服务职责和核心机制 |
| [测试与验证指南](tests/README.md) | `tests/README.md` | 测试矩阵、验证入口与执行方式 |
| [量化性能基准](docs/benchmark.md) | `docs/benchmark.md` | 性能测量、历史数据和复现方法 |
| [Web 控制台方案](docs/web-console.md) | `docs/web-console.md` | 宿主机侧 Web 演示工具 |
| [开源合规清单](docs/compliance.md) | `docs/compliance.md` | 第三方源码来源与许可证说明 |

开发与协作规范：[AGENTS.md](AGENTS.md)

---

## 许可证与合规说明

原始 MIT `xv6-riscv rev5` 源码保留 MIT License（见 [`src/LICENSE`](src/LICENSE)）；本队（`OS_proj7-dev`）及 2026 北航扩展版基线（[`xv6-vfs-hal`](https://gitlab.eduxiji.net/educg-group-48534-3136859/T2026100069911110-2748)）新增代码采用 **BSD-2-Clause License**（见 [`LICENSE`](LICENSE)）；LoongArch64 初始移植参考 [`xv6-loongarch-exp`](https://github.com/SKT-CPUOS/xv6-loongarch-exp)；赛题官方 VFS 测试用例源自 [`yanjun-wen/xv6-extend-vfs`](https://github.com/yanjun-wen/xv6-extend-vfs)（`GPL-3.0-only`，独立用户态测试源码，见 [`LICENSES/GPL-3.0-only.txt`](LICENSES/GPL-3.0-only.txt) 与 [`tests/VFS_TESTS_PIN.txt`](tests/VFS_TESTS_PIN.txt)）。自撰技术文档与图示遵循 **CC-BY-SA 4.0**。逐文件来源与完整声明见 [`NOTICE`](NOTICE) 与 [`docs/compliance.md`](docs/compliance.md)。

**AI 辅助声明**：本项目采用“架构师定边界与不变量、AI 辅助迭代实现、双架构全量回归与静态门禁把关”的协作模式，所有关键设计决策与排障提示词均归档于 [`docs/AI_prompts/`](docs/AI_prompts/README.md)。
