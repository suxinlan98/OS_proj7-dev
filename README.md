<div align="center">
  <img src="docs/assets/logo.svg" alt="胡闹 OS · HN-xv6" width="384" />
</div>

<div align="center">

<h3>AI 辅助的 xv6 纯机制微内核重构</h3>

<p><strong>2026 全国大学生计算机系统能力大赛操作系统设计赛（中西部与华南区域赛）· 胡闹 OS 战队</strong></p>

<p>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/平台-RISC--V%2064%20%C2%B7%20LoongArch64-334155" alt="平台" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/文件系统-xv6fs%20%C2%B7%20ext2%20%C2%B7%20FAT32-0F766E" alt="文件系统" /></a>
  <a href="tests/README.md"><img src="https://img.shields.io/badge/双架构回归-28%2F28%20PASS-15803D" alt="双架构回归" /></a>
  <a href="docs/architecture/README.md"><img src="https://img.shields.io/badge/架构-纯机制微内核%20%C2%B7%2010%20进程-B45309" alt="架构" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/开源协议-BSD--2--Clause-52525B" alt="开源协议" /></a>
</p>

<p>
  <a href="#评审速查">评审速查</a> ·
  <a href="#核心亮点">核心亮点</a> ·
  <a href="#快速开始">快速开始</a> ·
  <a href="#系统架构">系统架构</a> ·
  <a href="#性能对比">性能对比</a> ·
  <a href="#ai-辅助开发">AI 辅助开发</a> ·
  <a href="#文档导航">文档导航</a>
</p>

</div>

---

## 项目简介

**HN-xv6** 由 **胡闹 OS** 战队（苏莘岚、林梓森、罗康予，指导教师：李丁丁）基于 MIT `xv6-riscv rev5` 与 2026 北航扩展版基线（`xv6-vfs-hal`）重构而成。项目将进程管理、定时器多路复用、VFS、三套文件系统、块缓存与常规外设驱动完整迁出内核，构建为 **10 个核心用户态进程（`init` + 9 个常驻服务）**；内核彻底收敛为调度、虚存与 COW、能力化纯 IPC、中断路由、单目标时钟截止期与硬件 DMA 静默等基础机制（45 个系统调用由 64 位 `syscall_mask` 统一门控，零向上 IPC 回调），原生支持 **RISC-V 64** 与 **LoongArch64** 双架构以及 **xv6fs**、**ext2**、**FAT32** 三类文件系统。

> **演示与汇报材料**：[答辩PPT](docs/presentation/汇报PPT.pptx) · [系统设计方案](docs/design/design-proposal.pdf) · [Web控制台说明](docs/web-console.md) · 演示视频：[百度网盘在线观看](https://pan.baidu.com/s/11JAclkESvKIOe1PW0Zy5Rw?pwd=3c1j)（提取码 `3c1j`）

| 纯机制内核边界                                       | 用户态隔离与自愈                                         | 双架构回归与性能                                            | 实机 Demo 与 AI                            |
|:---------------------------------------------:|:------------------------------------------------:|:---------------------------------------------------:|:---------------------------------------:|
| **10,090 LOC**（`-7.3%`）<br>FS / 驱动 / 进程管理全部迁出 | **10 进程**（`init` + 9 服务）<br>核心 **1.9–4.2 ms** 自愈 | **28 / 28 PASS**（`133.8 s`）<br>较起点 **2.7×–6.3×** 提速 | **实机 Web 控制台**<br>**61 份** AI Prompt 归档 |

## 评审速查

下表按官方 [赛题评审要点](docs/official/赛题.md)（五项各占 20%）汇总本项目量化成果与直达验收入口：

| 评审维度                                                              | 核心成果与直达入口                                                                                                                                                                                                          |
|:----------------------------------------------------------------- |:------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| **设计精巧度**<br><code>Design&nbsp;·&nbsp;20%</code>                  | 进程 / VFS / 3 FS / 块缓存 / 驱动全面迁出，45 系统调用 `syscall_mask` 门控、单向 DAG 截断与无 IOMMU 硬件 DMA 静默；内核 `37 文件 · 10,090 LOC (-7.3%)`，经静态门禁确认无业务符号残留（[设计方案](docs/design/design-proposal.md) · [优势与创新](docs/innovation-analysis.md)） |
| **功能完成度**<br><code>Feature&nbsp;·&nbsp;20%</code>                 | **10 个核心进程**（`init` + 9 常驻服务）对称支撑 **RISC-V 64 / LoongArch64** 与 **xv6fs / ext2 / FAT32**（含 VFAT 长文件名），通过全部 xv6 rev5 与北航 VFS 测例（[架构说明](docs/architecture/README.md) · [开发日志](docs/development-log.md)）              |
| **运行稳定性**<br><code>Stability&nbsp;·&nbsp;20%</code>               | 双架构 **28/28 项**并发回归全绿（`133.8 s`）；8 服务单点崩溃自愈（核心 **1.9–4.2 ms**）与 4 波次 6 服务雪崩（**126.8 / 213.5 ms**）；WAL 重放、脏位 `fsck` 与失败回滚全覆盖（[测试指南](tests/README.md) · [性能基准](docs/benchmark.md)）                                   |
| **文档与AI**<br><code>Docs&nbsp;&amp;&nbsp;AI&nbsp;·&nbsp;20%</code> | 配套系统设计方案、开发日志、三路控制变量基准报告与合规清单，以及 **61 份**按 7 类主题归档的关键 AI Prompt 与人工审查闭环（[AI辅助开发](docs/ai-assisted-development.md) · [Prompt归档](docs/AI_prompts/README.md)）                                    |
| **Demo质量**<br><code>Live&nbsp;Demo&nbsp;·&nbsp;20%</code>         | 基于真实 QEMU PTY 的宿主机 **Web控制台**（`make web` 一行启动），支持双架构 / 1–8 核切换、8 步导览、全 8 服务雪崩注入与 `/ipcdemo` 实验，配套答辩PPT（[Web控制台](docs/web-console.md) · [答辩PPT](docs/presentation/汇报PPT.pptx)）                                      |

## 核心亮点

- **彻底的纯机制微内核边界**：进程管理、ELF 装载、VFS、三套文件系统与常规驱动全部迁出内核，仅自举 `init` 从内置只读 `services.cpio` 冷装载 9 个常驻服务；内核源码减至 **37 文件 · 10,090 LOC（`-7.3%`）**，由 [`check_repo.py`](.github/scripts/check_repo.py) 静态门禁持续确保内核 ELF 无已迁出业务符号残留。
- **能力化纯 IPC 与无环异步流水线**：端点权限正交拆分并以接收者代次隔绝重启后的旧句柄串台，内核态直接截断违反单向 DAG 层级的逆向同步调用；配合调用期 Memory Grant、动态 4 KiB 池化与 `AsyncCall` 批量回收支撑单线程高并发协作。
- **10 进程隔离与全链路诚实自愈**：系统由 **10 个核心进程（`init` + 9 个常驻服务）** 构成，其中 `init` 与 `procd` 受内核 `kkill()` 防杀保护作为最小用户态控制面 TCB，其余 **8 个服务**支持冷装配自愈、WAL/脏位 `fsck` 重挂与退避熔断。
- **无 IOMMU 下的逻辑设备隔离与 DMA 静默**：零原始物理地址暴露，外设逻辑映射、LoongArch 页对齐 PCI BAR、IRQ 与 64 位磁盘切片按最小权限隔离；驱动退出前双架构 HAL 回读确认 DMA 停机，失败设备永久熔断。
- **双架构对称交付与实机 Web 控制台**：同一套服务栈对称运行于 RISC-V 64 与 LoongArch64，全绿通过 **28/28 项**并发回归，并配套实时 QEMU PTY Web 控制台（`web/`）实现可视化验证、8 步导览与故障注入演示。

## 快速开始

### 1. 一键体验实机 Web 控制台与 Docker 环境

本地开发需双架构交叉工具链、QEMU（`>= 7.2`，LoongArch64 推荐 `>= 8.2`）及 Node.js（`>= 20`），也可直接使用预装全部依赖的 [`Dockerfile`](Dockerfile)：

```bash
# 本地环境检查，并启动宿主机 Web 控制台（访问 http://127.0.0.1:4173）
bash tests/check_env.sh
make web

# 或使用 Docker 开箱即用镜像（Windows / macOS / Linux 通用）
docker build -t xv6-microkernel .
# 进入容器交互开发终端
docker run --rm -it xv6-microkernel
# 容器内启动 Web 控制台（访问 http://localhost:4173）
docker run --rm -p 4173:4173 xv6-microkernel make web
```

### 2. 双架构全量验收与交互运行

测试体系覆盖 13 套常规 QEMU 套件与 `xv6fsd` WAL 崩溃恢复测试，共 **28 项双架构并发回归目标**（2026-12-27 主线 `d1df3cb` 全量 **28/28 PASS**，耗时 133.8 s），每场 QEMU 会话均运行在独立临时 `fs.img` 副本上：

```bash
# 静态门禁：链接检查、ABI 纯洁性与内核符号边界校验
python3 .github/scripts/check_repo.py

# 并发运行指定双架构 QEMU 测试套件
make test-parallel SUITES="microkernel fsck"

# 全量验证：环境检查、双架构构建、静态门禁与 28 项并发回归
make verify-all
```

手动编译并进入 QEMU 交互终端（产物隔离输出至 `build/riscv/` 与 `build/loongarch/`，按 `Ctrl-A X` 退出）：

```bash
# RISC-V 64（默认）
make -C src ARCH=riscv kernel/kernel fs.img
make -C src ARCH=riscv CPUS=3 qemu

# LoongArch64
make -C src ARCH=loongarch kernel/kernel fs.img
make -C src ARCH=loongarch CPUS=3 qemu
```

<details>
<summary>展开查看 xv6 Shell 常用实机体验命令（三卷挂载 / fsck / IPC 实验 / 自愈验证）</summary>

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

</details>

> 全部 28 项双架构套件明细与单架构调试方式见 [测试与验证指南](tests/README.md)，全量双架构验证记录见 [项目开发日志（第三章）](docs/development-log.md#第三章阶段性测试情况)。

## 系统架构

系统包含 **10 个核心进程（`init` + 9 个常驻服务）**：内核仅自举 PID 1 `init`，9 个剥离符号后的常驻服务打包为只读 `services.cpio` 嵌入 `init` `.rodata`，无需依赖磁盘即可完成冷启动与运行期原位重启。服务按严格单向无环层级（DAG）组织：同步与异步请求自上而下发起，硬件就绪与退出事件通过非阻塞异步通知向上传递。

| 层级                              | 进程                            | 职责说明                                                                             |
|:------------------------------- |:----------------------------- |:-------------------------------------------------------------------------------- |
| **监管层**<br>PID&nbsp;1           | `init`                        | 不可杀根监管者：内嵌 9 服务 `services.cpio` 冷装配、最小权限授权、事件驱动健康监管与退避熔断、只读服务目录                  |
| **进程层**<br>Tier&nbsp;105        | `procd`                       | 不可杀用户态 TCB：POSIX 进程树、`fork` 原子 `FROZEN` 装配、`wait`/`kill`/`proclist` 与流式 ELF64 装载 |
| **VFS&nbsp;层**<br>Tier&nbsp;110 | `vfsd`                        | 页分块池化每进程 FD 表与 `cwd`、打开文件表、内存管道、挂载表、树形 `dcache`、`ETXTBSY` 与统一异步挂载恢复              |
| **服务层**<br>Tier&nbsp;120        | `xv6fsd` / `ext2d` / `fat32d` | 三类独立文件系统后端，各自维护私有 O(1) 哈希 `bcache` 与异步写流水线，分别支持 WAL 恢复或脏位 `fsck`                 |
| **服务层**<br>Tier&nbsp;120        | `consoled`                    | 零硬件特权、零反向能力的终端行规程服务（规范输入、回显与非阻塞输出背压）                                             |
| **驱动层**<br>Tier&nbsp;130        | `virtio_diskd`                | 架构无关无缓存 VirtIO 块驱动，经逻辑 `dev_map`/`dev_ctl` 适配 MMIO/PCI、固定 DMA 页与 64 位切片隔离        |
| **驱动层**<br>Tier&nbsp;130        | `uartd`                       | 独占 16550A 串口逻辑 MMIO 与硬件 IRQ 的中断驱动字节流服务（4 KiB TX 环低水位通知）                          |
| **叶子层**<br>Tier&nbsp;135        | `timerd`                      | 独占单目标时钟截止期接口的定时器多路复用服务（静态保底 + 动态最小堆），承载 `pause()` 与监管退避定时                        |

![微内核分层与服务拓扑](docs/assets/architecture.svg)

> 详细的服务职责、IPC 与 Capability 状态机、流式 ELF64 装载与双架构 HAL 设计，见 [系统架构说明](docs/architecture/README.md)；架构取舍与设计边界见 [优势与创新点分析](docs/innovation-analysis.md#5-架构取舍与设计边界)。

## 故障隔离与自愈

在 10 个核心进程中，`init` 与 `procd` 受内核 `kkill()` 防杀保护构成最小用户态控制面 TCB；当其余 8 个可重启常驻服务任一异常退出时，内核立即隔离故障进程、唤醒阻塞/异步调用方并按序执行 IRQ 回收与硬件 DMA 静默清理。事件驱动的 `init` 经 `proc_reap()` 获知退出后，从内置只读 `services.cpio` 冷装配新实例并重新注入最小权限，经非阻塞异步 `PING` 探活就绪后恢复业务；短时间连续崩溃则经 `timerd` 线性退避后自动熔断。

![服务故障隔离与自愈流程](docs/assets/fault-recovery.svg)

## 性能对比

在相同宿主机（i7-13700HX）与 QEMU 11.1（`-smp 3`，相同 `-O` 编译选项与独立磁盘副本多轮中位数）下，仓库建立**原始宏内核起点（`c4efc2f`）— 公平对齐宏内核（`macro-ctrl`，同等回移植 ASID / COW / 64 位拷贝 / 无锁调度与 2 KiB 管道）— 9 服务纯机制微内核**三路控制变量对照：

- **真实微内核隔离税（对照 `macro-ctrl`，`getpid` ≈ 1.0× 校准）**：冷装配 9 服务启动仅增 **`+23 / +31 ms`**（`1.22× / 1.36×`），`512 B` 细粒度文件读写税为 **`1.86×–2.51×`**，100% 热缓存读随块大小扩至 `16 KiB` 收敛至 **`1.70× / 2.45×`**（保留 **41%–59%** 对齐宏内核带宽）。
- **端到端净收益（对照原始起点 `c4efc2f`）**：叠加本地核直移交、批量 I/O、异步写流水线与树形 `dcache` 后，三类文件系统 `vfsbench` 与 `usertests -q` 整体取得 **`2.7×–6.3×`** 净提速，同时内核源码减至 **37 文件 · 10,090 LOC（`-7.3%`）** 且业务子系统全部迁出内核。
- **核心原语与多核扩展**：同步直连 IPC 延迟 **`24.2 / 39.9 µs`**（LA64 / RV64），Memory Grant 峰值 **`1,075 / 660 MiB/s`**，`AsyncCall` 流水线提速 **`2.8×`**，4 核并发 IPC 扩展达 **`3.15×`（LA64）/ `2.34×`（RV64）**。
- **端到端故障恢复（MTTR）**：`consoled` / `timerd` / `uartd` 在 **`1.9–4.2 ms`（0 tick）** 内完成单点自愈，6 服务并发雪崩全栈恢复仅需 **`126.8 / 213.5 ms`**。

![双架构三路量化性能对比](docs/assets/benchmark.svg)

> 完整三路控制变量对照（`macro-raw` / `macro-ctrl` / 微内核）、六维微基准数据、5 张专题图表及复现命令，见 [双架构量化性能基准报告](docs/benchmark.md)。

## AI 辅助开发

本项目采用“**开发者主导架构与验收，AI 辅助分析与实现**”的工程闭环：微内核职责边界、IPC 与 Capability 安全模型、服务 DAG 拓扑及恢复语义均由团队决策，并通过 [`AGENTS.md`](AGENTS.md) 固化仓库不变量与分层验证纪律；所有合入改动均经人工审查、[`check_repo.py`](.github/scripts/check_repo.py) 静态门禁与双架构回归实测验收。

开发过程中沉淀的 **61 份**关键工程 Prompt 已按 7 大主题（架构 `28` / 文档 `11` / Web 控制台 `9` / 排障 `7` / 构建 `2` / 测试 `2` / 协作规范 `2`）分类归档于 [`docs/AI_prompts/`](docs/AI_prompts/README.md)，完整协作方式与典型纠偏案例见 [AI 辅助开发说明](docs/ai-assisted-development.md)。

## 仓库结构

```text
.
├── src/
│   ├── kernel/     # 纯机制微内核（core/ ipc/ mm/ dev/ arch/）
│   ├── abi/        # 平台无关跨层协议头（blk/fs/vfs/pm/timer 等）
│   ├── include/    # 用户态共享文件系统与 FD 头文件
│   ├── user/       # 运行时库（lib/）、核心服务（srv/）、工具与测例
│   ├── tests/      # 装入镜像的测试脚本与示例（cmds.sh、hello.c）
│   └── mkfs/       # xv6fs / FAT32 / services.cpio 镜像打包工具
├── tests/          # 28 项双架构回归套件与并发调度器（runner/）
├── web/            # 宿主机实机 Web 演示控制台（PTY 桥接与导览）
├── docs/           # 设计方案、开发日志、基准报告、Prompt 归档与 PPT
├── .github/        # 双架构 CI 工作流与静态门禁（check_repo.py）
├── Dockerfile      # Ubuntu 24.04 双架构参考开发镜像
└── Makefile        # 顶层双架构并发测试、Web 控制台与全量验证入口
```

## 文档导航

完整分类索引见 [文档中心](docs/README.md)。常用文档入口：

| 文档                                        | 内容说明                                                                                                                     |
|:----------------------------------------- |:------------------------------------------------------------------------------------------------------------------------ |
| [系统设计方案](docs/design/design-proposal.pdf) | 架构设计、IPC/Capability、异步机制、故障恢复与双架构适配，另附 [Markdown](docs/design/design-proposal.md) / [Word](docs/design/design-proposal.docx) |
| [系统架构说明](docs/architecture/README.md)     | 10 进程分层拓扑、能力状态机、逻辑设备授权与 DMA 静默、服务监管自愈                                                                                    |
| [项目开发日志](docs/development-log.md)         | 全周期重构路线、关键排障记录、28/28 双架构回归验证及团队协作                                                                                        |
| [优势与创新点](docs/innovation-analysis.md)     | 五项核心设计特点、三项工程贡献、源码锚点与架构取舍分析                                                                                              |
| [量化性能基准](docs/benchmark.md)               | 双架构三路控制变量对照、真实隔离税拆解、六维微基准与复现步骤                                                                                           |
| [AI辅助开发](docs/ai-assisted-development.md) | AI 协作模式、工具记录、人工审查闭环与典型案例（[61 份 Prompt 归档](docs/AI_prompts/README.md)）                                                    |
| [Web控制台](docs/web-console.md)             | 双架构实机交互控制台、10 进程故障自愈与熔断、IPC 实验及 8 步导览设计                                                                                  |
| [测试与验证](tests/README.md)                  | 28 项双架构测试套件说明、并发调度参数与静态门禁校验                                                                                              |
| [答辩PPT](docs/presentation/汇报PPT.pptx)     | 区域赛项目汇报演示文稿                                                                                                              |
| [开源合规清单](docs/compliance.md)              | 开源协议体系、上游基线锚点与逐文件第三方来源（另见 [协作规范](AGENTS.md)）                                                                             |

---

## 许可证与合规说明

本队新增代码采用 **BSD-2-Clause License**（[`LICENSE`](LICENSE)），原始 MIT `xv6-riscv rev5` 源码保留 **MIT License**（[`src/LICENSE`](src/LICENSE)），自撰技术文档与图示遵循 **CC-BY-SA 4.0**。逐文件来源与完整声明见 [`NOTICE`](NOTICE) 与 [`docs/compliance.md`](docs/compliance.md)。

<details>
<summary>展开查看逐项上游基线与第三方来源细则</summary>

- **原始内核基线**：MIT `xv6-riscv rev5` 源码保留 MIT License（见 [`src/LICENSE`](src/LICENSE)）。
- **本队与北航扩展基线**：本队（`OS_proj7-dev`）及 2026 北航扩展版基线（[`xv6-vfs-hal`](https://gitlab.eduxiji.net/educg-group-48534-3136859/T2026100069911110-2748)）新增代码采用 **BSD-2-Clause License**（见 [`LICENSE`](LICENSE)）。
- **LoongArch64 移植参考**：初始移植参考 [`xv6-loongarch-exp`](https://github.com/SKT-CPUOS/xv6-loongarch-exp)。
- **官方 VFS 测试用例**：源自 [`yanjun-wen/xv6-extend-vfs`](https://github.com/yanjun-wen/xv6-extend-vfs)（`GPL-3.0-only`，独立用户态测试源码，见 [`LICENSES/GPL-3.0-only.txt`](LICENSES/GPL-3.0-only.txt) 与 [`tests/VFS_TESTS_PIN.txt`](tests/VFS_TESTS_PIN.txt)）。
- **文档与图示**：自撰技术文档与图示遵循 **CC-BY-SA 4.0**；逐文件来源与完整声明见 [`NOTICE`](NOTICE) 与 [`docs/compliance.md`](docs/compliance.md)。

</details>
