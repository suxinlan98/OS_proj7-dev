<div align="center">

# HN-xv6

面向 **RISC-V 64** 与 **LoongArch64** 双架构的 xv6 纯机制微内核操作系统

<p>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/平台-RISC--V%2064%20%C2%B7%20LoongArch64-2563EB" alt="平台" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/文件系统-xv6fs%20%C2%B7%20ext2%20%C2%B7%20FAT32-0F766E" alt="文件系统" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/架构-纯机制微内核-D97706" alt="架构" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/开源协议-BSD--2--Clause-475569" alt="开源协议" /></a>
</p>

[项目简介](#项目简介) · [系统架构](#系统架构) · [主要特性](#主要特性) · [性能基准](#性能基准) · [构建与运行](#构建与运行) · [测试与验证](#测试与验证) · [文档](#文档)

</div>

---

## 项目简介

本项目参加 **2026 年全国大学生计算机系统能力大赛操作系统设计赛（中西部与华南区域赛）**，赛题为 **AI 辅助的 xv6 微内核化重构**。

我们在 MIT `xv6-riscv rev5` 与 2026 北航扩展版基线（`xv6-vfs-hal`）的基础上，将 VFS、文件系统、块缓存和常规外设驱动等业务迁移至用户态服务；内核保留进程调度、虚拟内存管理、IPC 与 Capability、陷阱和中断处理、硬件资源授权与受控设备映射，以及 ELF/initramfs 装载等基础机制。系统面向 RISC-V 64 与 LoongArch64 双架构，支持 xv6fs、ext2 与 FAT32 三种文件系统，并提供进程级故障隔离与按服务类型的运行期恢复。

## 系统架构

系统通过只读 `initramfs` 嵌入 8 个核心服务程序：`init` 与 7 个常驻用户态服务。各常驻服务运行在独立地址空间，通过 IPC 与最小权限 Capability 协作。在当前服务模型中，服务按 `vfsd` → 文件系统后端/`consoled` → `virtio_diskd`/`uartd` 的方向分层；同步请求沿该依赖方向向下调用，异步就绪事件以非阻塞通知向上传递。

- `init`：监督常驻服务，负责服务启动与故障重启、退避熔断，以及 IRQ、设备和初始 Capability 授权。
- `vfsd`：维护每进程 FD 表与 cwd、打开文件表、内存管道、挂载表、dcache/vnode 缓存与命名空间。
- `xv6fsd`、`ext2d`、`fat32d`：xv6fs、ext2 与 FAT32 文件系统服务。
- `virtio_diskd`：用户态 VirtIO 块驱动；`uartd`、`consoled`：串口驱动与终端行规程。

**Guest 与宿主机边界**：Guest 侧由 xv6 内核、`init` 与上述 7 个常驻服务组成；仓库中的 `web/` 是宿主机侧 Web/QEMU PTY 演示工具，其前端、Node 服务及 `web/public/audio/` 离线语音资产不属于 Guest 内核或常驻服务。

![微内核分层与服务拓扑](docs/assets/architecture.svg)

服务职责、IPC 与 Capability 状态机、抽象 ELF 流装载与双架构硬件抽象见 [系统架构说明](docs/architecture/README.md)。

## 主要特性

- **VFS 与文件系统**：VFS、块缓存与 xv6fs/ext2/FAT32 三类文件系统均在用户态服务中运行，三类文件系统后端各自维护独立的 `bcache`。xv6fs 支持 WAL 日志恢复与孤儿 inode 回收；ext2 与 FAT32 支持 dirty-bit 挂载自愈、孤儿块/簇回收和离线 `fsck`。
- **服务隔离与恢复**：7 个常驻服务运行在独立地址空间。与故障服务无依赖且自身资源状态允许的路径可以继续运行；依赖故障服务的在途请求可能失败，旧 FD、目录句柄和 cwd 按失效规则处理，不会透明恢复。`init` 从只读内存镜像重启故障服务，按服务类型执行挂载恢复、xv6fs WAL 恢复或 ext2/FAT32 dirty-bit 自愈；对重复崩溃执行退避与熔断。服务恢复不提供进程检查点。
- **IPC 与 Capability**：Endpoint 权限按 `CAP_R`、`CAP_W`、`CAP_N` 等分权，`CAP_R` 唯一接收者与 `receiver_epoch` 使服务退出或 `exec` 后的旧代次失效；`topo_tier` 约束当前服务模型选定的同步 IPC 调用方向，异步非阻塞通知路径不属于该同步方向检查，该机制不构成对任意 IPC 调用图无环或全局无死锁的证明。IPC 还支持调用期内存授权、具名 Capability 查找与 `AsyncCall` 异步请求，并通过每进程 `mm_lock` 保护并发跨地址空间拷贝。
- **设备资源与 DMA**：无 IOMMU 环境下，驱动异常退出时按资源状态执行 IRQ 清理和 DMA quiesce；只有确认设备不再访问相关内存且不存在其他活动 DMA 映射后，才释放相应映射和页面，无法确认安全或仍有其他活动映射时隔离相关页面。DMA quiesce 不等于所有在途 I/O 已完成或数据已经持久化。块驱动通过卷标识进行分区访问隔离。
- **双架构支持**：同一套内核机制与服务栈运行于 RISC-V 64 与 LoongArch64，支持 xv6fs（含日志恢复）、ext2 与 FAT32（含长文件名）。

## 性能基准

在相同宿主机与 QEMU 11.1.3（3 核）环境下，`docs/benchmark.md` 记录了一组历史性能对比：宏内核基线为 `c4efc2f`，历史性能报告提交为 `7f7be24`（2026-12-22 为报告提交日期），微内核实际被测源码提交及实际测量日期无法从仓库现有记录确认。报告数据中，RISC-V 64 与 LoongArch64 上三类文件系统顺序读写与 `usertests -q` 综合负载较基线提速 **2.3×–5.5×**；内核源码（C/ASM）减少约 **23.6%**，双架构内核 `.text` 缩减约 **15%**（RV64 15.4%，LA64 15.0%）。这些数据属于历史报告结果，不代表当前 HEAD 或最新 `origin/main` 的重新实测。仓库检查脚本 `check_repo.py` 定义了 8 类文件系统、块缓存和常规驱动相关的内核 ELF 禁用符号规则，并根据相应子系统迁移情况启用；该检查不覆盖所有可能的间接耦合。

历史报告同时记录了双架构写时复制（COW）、同步 IPC 本地核直递与系统调用合并、独立块缓存和 16 KiB 批量 I/O 等优化。由于该对比包含多项工程改动，不能将整体差异单独归因于某一项优化。

![双架构量化性能对比](docs/assets/benchmark.svg)

完整测试环境、guest ticks 明细、IPC 与服务自愈专项耗时及复现步骤见 [双架构量化性能基准报告](docs/benchmark.md)。

## 构建与运行

### 环境准备

本地开发可通过自检脚本核对双架构交叉工具链与 QEMU（`>= 7.2`，LoongArch64 推荐 `>= 8.2`）；运行宿主机侧 Web 演示控制台（基于 QEMU PTY）还需 Node.js `>= 20`。也可以直接使用预装依赖的 [`Dockerfile`](Dockerfile)：

```bash
# 本地环境检查与宿主机侧 Web 演示控制台启动
bash tests/check_env.sh
make web                                                      # 本地启动宿主机侧 Web 演示控制台（http://127.0.0.1:4173，支持 RV64 ↔ LA64 切换）

# 或使用 Docker 开箱即用环境（Windows / macOS / Linux 通用）
docker build -t xv6-microkernel .
docker run --rm -it xv6-microkernel                           # 进入交互开发终端
docker run --rm -p 4173:4173 xv6-microkernel make web         # 启动宿主机侧 Web 演示控制台，浏览器打开 http://localhost:4173
```

### 双架构构建与交互运行

编译产物按架构隔离输出至 `build/riscv/` 与 `build/loongarch/`，启动 QEMU 后按 `Ctrl-A X` 退出：

```bash
# RISC-V 64（默认）
make -C src ARCH=riscv kernel/kernel fs.img
make -C src ARCH=riscv CPUS=3 qemu

# LoongArch64
make -C src ARCH=loongarch kernel/kernel fs.img
make -C src ARCH=loongarch CPUS=3 qemu
```

进入 xv6 shell 后，可体验多文件系统挂载、离线一致性检查与服务恢复测试：

```sh
mkdir /mnt
mount ext2 /mnt
ls /mnt
umount /mnt
fsck ext2
svcrecovertest
```

## 测试与验证

```bash
python3 .github/scripts/check_repo.py          # 静态链接、ABI 纯洁性与内核符号门禁
make test-parallel SUITES="microkernel fsck"   # 并发运行指定双架构套件
make verify-all                                # 环境检查、构建、静态门禁及全量回归
```

`tests/` 包含 13 个常规测试套件目录；`crash` 由 `src/test-xv6.py` 驱动，不对应独立测试目录。`run_parallel.py` 中登记 14 类测试，覆盖 RISC-V 64 与 LoongArch64，共 28 个双架构测试目标。具体套件与执行方式见 [测试与验证指南](tests/README.md)。

测试目标数量不代表当前 HEAD 已全部执行并通过。历史阶段性验证结果见 [项目开发日志](docs/development-log.md)。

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
├── tests/              # 测试套件、并发调度器（runner/）与 tests/README.md
├── web/                # 宿主机侧 Web/QEMU PTY 演示工具（前端、Node 服务与离线语音素材）
├── docs/               # 文档中心入口 docs/README.md 与分类文档、官方材料、图示素材
├── .github/            # 双架构 CI 工作流与静态门禁（check_repo.py）
├── Dockerfile          # Ubuntu 24.04 双架构参考开发镜像
└── Makefile            # 顶层双架构并发测试与全量验证入口
```

## 文档

完整文档分类与索引见 [docs/README.md](docs/README.md)。常用入口：

- [系统设计方案](docs/design/design-proposal.md) · [项目开发日志](docs/development-log.md) · [优势与创新点分析](docs/innovation-analysis.md) · [AI 辅助开发说明](docs/ai-assisted-development.md) · [答辩 PPT](docs/presentation/汇报PPT.pptx)
- [系统架构说明](docs/architecture/README.md) · [测试与验证指南](tests/README.md) · [量化性能基准](docs/benchmark.md) · [Web 控制台方案](docs/web-console.md) · [开源合规清单](docs/compliance.md)
- [开发与协作规范](AGENTS.md) · [AI Prompt 归档](docs/AI_prompts/README.md)

---

## 许可证与合规说明

原始 MIT `xv6-riscv rev5` 源码保留 MIT License（见 [`src/LICENSE`](src/LICENSE)）；本队（`OS_proj7-dev`）及 2026 北航扩展版基线（[`xv6-vfs-hal`](https://gitlab.eduxiji.net/educg-group-48534-3136859/T2026100069911110-2748)）新增代码采用 **BSD-2-Clause License**（见 [`LICENSE`](LICENSE)）；LoongArch64 初始移植参考 [`xv6-loongarch-exp`](https://github.com/SKT-CPUOS/xv6-loongarch-exp)；赛题官方 VFS 测试用例源自 [`yanjun-wen/xv6-extend-vfs`](https://github.com/yanjun-wen/xv6-extend-vfs)（`GPL-3.0-only`，独立用户态测试源码，见 [`LICENSES/GPL-3.0-only.txt`](LICENSES/GPL-3.0-only.txt) 与 [`tests/VFS_TESTS_PIN.txt`](tests/VFS_TESTS_PIN.txt)）。自撰技术文档与图示遵循 **CC-BY-SA 4.0**。逐文件来源与完整声明见 [`NOTICE`](NOTICE) 与 [`docs/compliance.md`](docs/compliance.md)。

**AI 辅助声明**：我们在开发过程中使用 AI 工具辅助代码分析、实现和文档整理，关键设计与代码修改由团队审查。相关 Prompt 记录见 [`docs/AI_prompts/`](docs/AI_prompts/README.md)。
