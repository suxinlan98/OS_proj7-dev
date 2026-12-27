# HN-xv6 双架构微内核 Web 控制台设计方案

本文档定义面向赛题 Demo 展示与交互式验收的 **HN-xv6 微内核实机 Web 控制台** 完整工程设计方案，涵盖评审维度映射、博朗工业仪表视觉与四视图详细规格、10 进程（`init` + 9 服务）交互式故障与熔断实验矩阵、自控节奏的交互式图文配图导览机制，以及基于仓库真实源码约束的零内核污染前后端实现架构。

![HN-xv6 Web 控制台定稿概念图](assets/web-console-concept.png)

---

## 一、设计目标与评审维度映射

依据 [赛题要求](official/赛题.md)（Demo 质量 20%、设计精巧度 20%、功能完成度 20%、运行稳定性 20%、文档质量 20%）与区域赛技术方案（项目执行展示 30% + 演示视频 20%），本控制台不仅作为录制演示视频的视觉载体，更直接将四大核心工程成果转化为**评委可亲手验证的实机证据**：

| 控制台核心能力 | 对应评审维度 | 评委可直观验证的实机证据 |
| :--- | :--- | :--- |
| **`01 分层拓扑与 IPC 自愈` + `</> 查看源码`** | Demo 质量 · 设计精巧度 · 运行稳定性 | 一眼看清 12 节点多级用户态 DAG（`sh` / `init` + `procd` / `vfsd` + 3×FS / `consoled` + `virtio_diskd` / `uartd` / `timerd` + Kernel TCB）、用户/内核特权边界、`EIPC_TOPO` 单向截断、同步 IPC 与 `CAP_N` 异步通知；任意点击 10 个核心进程实机 `kill` 验证自愈/防杀（`init` + `procd`）/熔断，并直链真实 `src/` 源码 |
| **`02 三卷文件系统`（实机命令 1:1 映射）** | 功能完成度 · 运行稳定性 | 同时操作 `xv6fs`（`/`）、`ext2`（`/mnt`）、`FAT32`（`/fat`，含 LFN），验证跨卷复制、在线强杀单卷服务时其余卷零中断、异步事务重挂与离线 `fsck` 一致性检查 |
| **`03 双架构性能与不变量验真`** | 设计精巧度 · 功能完成度 · 运行稳定性 | 实时解析磁盘 `build/{riscv,loongarch}/kernel/kernel` ELF `.text`/`.symtab` 9/9 门禁与 `src/kernel/**/*.{c,S}` 源码 LOC 对照宏内核基线（`c4efc2f`），同屏对比双架构端到端 **2.7×–6.3×** 提速，并支持实机跑 `vfsbench` 及 4 项核心不变量测试（`ipctest` 19 项 / `svcrecovertest` 全 8 服务 / `fscktest` / `dvmmaptest+pmemtest`） |
| **`04 IPC 机制实验`（`/ipcdemo`）** | 设计精巧度 · 安全隔离 · 演示直观度 | 零内核修改、零新增 syscall，通过轻量用户态程序 `ipcdemo`（基于 `proc_fork_cfg`、`proclist`、`timerd` 与 `IPC_MSG_ASYNC`）实机演示 Badge 防伪造、`EIPC_TOPO` 单调升层与死锁截断、零拷贝 Grant 越权防御、`AsyncCall` 并发管线与直连 IPC vs VFS Pipe 对比，前端实时渲染返回码、耗时对比与 SVG 泳道图 |
| **`MOD.B // LIVE QEMU PTY` + 交互式图文导览** | Demo 质量 · 现场答辩效率 | 100% 真实 QEMU 伪终端输出杜绝“假动画”质疑；8 步自控节奏交互引导框配合通俗中文讲解、定制 SVG 原理配图、一键实机演示与源码直达，零语音打扰、零节奏强推，随时无缝自由探索 |

---

## 二、总体视觉与四视图完整规格

### 1. 视觉与空间约束（Braun Instrument 定稿）
- **美学与直观平衡**：采用博朗工业精密仪表风——暖灰阳极氧化铝机身（`#E8E7E2` / `#F6F5F1`）、纯墨黑（`#1A1A18`）、博朗国际橙（`#EA580C`，专用于当前选中链路与故障焦点）、沉静翠绿（`#15803D` / `#22C55E`，专用于健康指示与 `CAP_N` 异步通知）。克制用色但**绝不为了极简隐藏层级与 IPC 语义**。
- **双段式单屏骨架**：`50px 顶部仪表栏`（含四视图切换、`1× / 0.3× 慢动作` 开关、`架构导览` 开关、`RV64 / LA64` 切换、SMP 核数选择 `1/2/3/4/6/8 核` 与实读 TCB 徽章）+ `全高核心双模块工作区（MOD.A 左 61% · MOD.B 右 39% 始终常驻）`，去除冗余底栏以最大化拓扑与终端可视面积。
- **硬件感知双架构切换（`RV64` ↔ `LA64`）**：拨动右上角架构开关即切换真实 QEMU 进程（`qemu-system-riscv64` / `qemu-system-loongarch64`，均 `-smp 3`），同步联动更新界面全部平台实证信息（TCB `.text` 与 `FS/驱动` 符号门禁均实时解析磁盘已编译 ELF，冷启动耗时来自本次 QEMU 实测）：
  - **`RV64`**：`Sv39` · `VirtIO-MMIO v2` · `PLIC` · `128M` · `MMIO Status=0 复位回读静默`；
  - **`LA64`**：`4 级页表` · `VirtIO-PCI Modern` · `EXTIOI` · `1G` · `PCI Bus Master=0 回读静默`。

### 2. 视图 `01`：分层拓扑与 IPC 自愈（主视图）
- **明确层级带（Horizontal Architectural Lanes）**：
  - 左侧竖向护栏圈定 **`用户态隔离地址空间 · 9 核心服务 DAG`**，横向划分为 4 条交替浅底色层级带并配中英文标尺：**`应用与监管 (Tier 0：sh / init)` → `进程与 VFS (T105 procd · T110 vfsd)` → `文件系统与终端层 (Tier 120：3×FS / consoled)` → `硬件驱动与定时器 (T130 virtio_diskd / uartd · T135 timerd)`**。
  - 右侧竖向约束标尺标明 **`EIPC_TOPO · 同步调用单向下行 ↓`**，悬停/点击时展示 FROZEN 预启动锁定与截断判据（`caller->topo_tier >= ep->receiver->topo_tier → EIPC_TOPO`）并可一键跳转至 `src/kernel/ipc/ipc.c`。
  - `T130/T135` 与底部黑块之间以全宽虚线与居中胶囊清晰划出 **`▲ 用户态独立进程 · 特权边界 (IPC / 设备 / 中断) · 内核 TCB ▼`**。
- **直观 IPC 图谱与真实因果脉冲**：
  - 顶栏图例固定区分 4 类通路：**同步 IPC 下行实线箭头**、`CAP_N` 异步通知上行绿虚线箭头（`procd → init` 退出门铃与 `uartd → consoled` 硬件就绪；`consoled` 对 `vfsd` 零反向能力）、当前选中链路博朗橙高亮、`init` 9 服务监管重启点线弧；关键通道直接挂载协议与隔离徽章（`ipc_call · vfs_abi`、`pm_abi · fork/exec/ps`、`fs_abi (FS_OP_* · nlookup)`、`console_abi · AsyncCall`、`Slice: XV6 / EXT2 / FAT32`、`CAP_N RX/TX ↑`、`timer_abi · 叶子`、`dev_map · pmem · DMA 静默 ✓`、`dev_map · UART0_IRQ`、`SYS_timer_ctl`）。
  - **分层逐跳接力示意动画（无虚假延迟/抓包）**：不做无意义的持续跑马灯；仅当真实 QEMU 命令触发时（无论是 UI 操作还是终端直接敲击命令），沿微内核分层（`Tier 0 → 105 → 110 → 120 → 130/135 → TCB → 回传 / CAP_N 异步通知`）逐跳推进并回传，在顶部路径示意条实时标明协议层（`pm_abi`/`vfs_abi`/`fs_abi`/`blk_abi`/`console_abi`/`uart_abi`/`timer_abi`/`dev_map`）与隔离属性（`CAP_VFSD`、`VFS_BADGE_PM`、单调 `Epoch Badge`、64 位 `BLK_SLICE_BADGE`、`CAP_N` 非阻塞上报等），并明确标注「架构路径示意 · 非抓包」且支持本地重放。
- **底部选中节点实体操控区（Node Control Deck）**：
  - 节点卡片内不塞冗余按钮；点击任意 12 个节点后，下方操控区支持 **`[故障自愈]`** 与 **`[能力与权限契约]`** 双子页原位切换：
    - 标题行：`SELECTED: <svc>` + 真实 `PID` 状态胶囊 + **实时重启代次 `Gen N`（已重启次数）** + **`</> 源码`** 按钮 + **`⚡ 全服务雪崩自愈 (8 服务)`** 按钮（一条 `kill` 命令同时强杀全部 8 个可重启守护服务，仅留内核、PID 1 `init` 与 `procd` TCB 自动全员重建）；
    - **`故障自愈` 页**：4 项结构化诊断卡（`能否恢复` · `IPC 与隔离边界` · `硬件/状态门禁` · `如何恢复（实时步骤）`）+ 底部最小权限速览条；
    - **`能力与权限契约` 页**：逐行核对自 `src/user/srv/init.c` 声明式 `svc_manifest` 的静态最小权限契约（注入的命名能力 `CAP_NAME_*`、权限位 `CAP_R/W/N/GRANT_*`、64 位切片/代次 `Badge`、`proc_priv` 系统调用/设备/IRQ/DMA 掩码与显式拒绝项），结合当前实机 `PID` 与重启代次（含 `vfsd` 实时推算 `vfs_client_epoch`），并支持一键定位 `init.c` 对应源码。
    - 右侧实体拨钮：**`强制终止 kill <pid>`**（对 `init`/`procd` 变为 `尝试终止 kill <pid>`）与 **`连杀测试崩溃熔断`**。

### 3. 视图 `02`：三卷文件系统（与 `MOD.B` 1:1 命令联动）
- **顶部三卷状态卡**：并列展示 **`/`（`xv6fs · dev 1 · WAL`）**、**`/mnt`（`ext2 · dev 2 · s_state`）**、**`/fat`（`FAT32 · dev 3 · LFN`）**，每张卡实时显示挂载状态、所属服务进程与 PID（`xv6fsd` / `ext2d` / `fat32d`），并提供：
  - `挂载 (mount)` / `卸载 (umount)` 物理开关（根卷 `/` 只读标示不可卸载）；
  - **`强制终止该卷服务`** 快捷故障按钮——让评委在浏览文件过程中直接击杀 `ext2d`，立刻切到 `/fat` 验证零中断读写，再切回 `/mnt` 刷新并打开原文件亲眼验证自动重挂与数据完好。
- **中部文件操作区**：简洁文件表（名称 / 类型 / inode / 大小），支持新建目录、创建与编辑文本、双击预览内容、**跨卷复制**（如 `/mnt/demo.txt → /fat/copy.txt`，同步触发 `ext2d` 读 + `fat32d` 写）与删除。
- **离线 `fsck` 双重保护验证**：提供 **`离线自检 (fsck)`** 按钮；卷处于卸载状态时直接执行 `fsck ext2` / `fsck fat32` 并显示 `clean (N repaired)` 徽章；若卷仍在挂载中，诚实展示「已挂载卷受 `vfsd` 与后端双重保护拒绝离线 `fsck`」，并提供一键 `umount → fsck → mount` 闭环演示。

### 4. 视图 `03`：双架构性能基准与不变量验真
- **顶部实时体量与 ELF 门禁摘要**：服务端 `kernel-metrics.ts` 直接解析磁盘上的 `build/{riscv,loongarch}/kernel/kernel`（ELF64 `.text`/`.rodata`/`.data`/`.bss` 与 `.symtab`/`.strtab` **9/9 类禁用符号门禁**，新增第 9 类 `procd/initramfs/ipc_kcall`）并实时扫描 `src/kernel/**/*.{c,S}` LOC，对照历史宏内核基线（`c4efc2f`）动态计算真实增减百分比，彻底杜绝过时硬编码数字；支持一键 `↻ 实读 ELF/LOC` 立即刷新。
- **中部双架构量化对比与实机测速**：展示 `xv6fs`、`ext2`、`FAT32` 与 `usertests -q` 的双架构加速比（`2.7×–6.3×`，见 [benchmark.md](benchmark.md)），并配备 **`当前实机运行 vfsbench`** 按钮——在 `MOD.B` 真实执行 `vfsbench` 并将本次实测 ticks 与壁钟耗时以博朗橙叠加标记在对比条上。
- **底部微内核核心不变量一键验真（4 项真实测试芯片）**：点击后在 `MOD.B` 实机执行并实时解析 `PASS/FAIL`：
  1. **`ipctest`**（19 项能力授权、FROZEN 装配、动态 `kpool`、`EIPC_TOPO` 死锁截断、`timerd` 与 `AsyncCall` 回归）
  2. **`svcrecovertest`**（全 8 可重启服务含 `timerd` 崩溃重启、多波次雪崩与挂载/缓存洁净态幂等回归）
  3. **`fscktest`**（`ext2` / `FAT32` 脏位挂载自愈、已挂载拒绝与孤儿回收验证）
  4. **`dvmmaptest + pmemtest`**（普通用户进程非法调用 `dev_map` / `dev_ctl` / `devinfo` / `pmem_alloc` 权限拒绝验证）

### 5. 视图 `04`：IPC 核心机制实机攻防与对比实验
- 在不修改内核源码、不新增任何内核 syscall 的前提下，打包独立轻量用户态程序 `src/user/tests/ipcdemo.c` 到 `fs.img`（内核与 TCB 字节级零变化），通过 `POST /api/ipc-lab/run` 支持单卡独立实测或一键运行全部 5 项实验：
  1. **`01 能力权限与防伪造 Badge`（攻防）**：工厂句柄拒收发（`EIPC_PERM`）、单 `CAP_R` 唯一性（`EIPC_BUSY`）、scoped `CAP_GRANT_W` 单调性防篡改（`EIPC_PERM`）、`proc_fork_cfg` / `fork()` 自动剥离管理能力（`CLOFORK`）、伪造 `req.badge=0xDEADBEEF` 被内核强制覆写为 `0xCAFE1234`。
  2. **`02 EIPC_TOPO 分层死锁截断`（攻防）**：普通进程通过 `proc_fork_cfg` 越权申请服务层 `Tier 100` 与运行期 `proc_set_tier` 遭拒、单调升层 `20→30` 放行而降层 `20→15`/`30→20` 遭拒、`Mid(20)→Leaf(30)` 合法下行放行、逆向/同层/自呼即时返回 `EIPC_TOPO (-7)`、`CAP_N` 异步通知合法上行。
  3. **`03 零拷贝临时内存授权边界`（攻防）**：`ipc_call_grant` 隐藏调用方 VA，攻击只读窗写入（`EIPC_PERM`）、越界读取（`EIPC_INVAL`）、读只写窗（`EIPC_PERM`）及回复后重用 `rcvid` 读取（`EIPC_DEAD` 自动撤销）。
  4. **`04 AsyncCall 并发管线 vs 同步串行`（对比）**：同负载 6 笔经 `timerd` 慢 I/O 请求实测对比同步串行 `ipc_call` 与经动态 `kpool` + `IPC_MSG_ASYNC` 直收+批量收割的非阻塞并发 `ipc_acall`/`ipc_areap`（峰值并发 `peak=6`、逆序 Cookie `[5,4,3,2,1,0]` 收割与服务中途崩溃 3/3 `EIPC_DEAD` 确定性回收）。
  5. **`05 内核直连 IPC vs 用户态 POSIX Pipe`（对比）**：2000 轮 `88B/40B` 往返实测对比内核直连 `ipc_call + ipc_reply_recv` 与经由 `vfsd` 转发的 `pipe(write/read)`。
- 前端同时展示客机真实 `uptime()` ticks（10 Hz）与服务端 UART 流式实测宿主机 `wallMs`，并渲染含真实子进程 PID 与拦截标记的交互式 SVG 泳道图与源码直达入口。

### 6. 常驻右模块 `MOD.B // LIVE QEMU PTY`
- 暖炭黑（`#1A1A18`）`xterm.js` 真实伪终端，标头显示绿色在线点、`RV64/LA64 · SMP <N>` 与真实冷启动耗时；高亮关键输出行（`init: restarted ...`、`crash loop detected`、回读校验与测试结果）。
- 底部保留常用键帽（`⌘ 快捷指令`、`mount 三卷`、`ps`）与 `RESET`，并内置可展开的**分类快捷指令集（31 条实机命令，按「系统进程 / 三卷存储 / IPC 安全 / 故障自愈 / 性能回归」5 类分组）**，点击即可向实机下发并同步刷新左栏拓扑、视图 `03`/`04` 状态。

---

## 三、10 进程交互式故障与熔断实验矩阵

拓扑图中全部 10 个核心常驻进程（`init` + 9 服务）均可直接点选试验，系统真实下发对应命令并实时解析恢复轨迹；同时在 `</> 查看源码` 抽屉中直链核心源码：

| 选中进程 | 层级 | 强制终止后「能否恢复？」 | 「如何恢复」实时链路与验证要点 | 关联源码入口 |
| :--- | :---: | :--- | :--- | :--- |
| **`init`** | Tier 0 (PID 1) | **内核拒绝终止（防杀保护）** | 内核 `kkill()` 显式拒绝杀死 PID 1；执行 `kill 1` 后监管根进程纹丝不动，界面高亮内核保护边界 | `src/user/srv/init.c` · `src/kernel/core/proc.c` |
| **`procd`** | Tier 105 | **内核拒绝终止（用户态 TCB）** | 内核 `kkill()` 与 `PM_OP_KILL` 显式拒绝杀死持有 `SYSCALL_MASK_PM` 的 `procd`，守住易失用户进程树与流式 ELF64 装载中枢 | `src/user/srv/procd.c` · `src/abi/pm_abi.h` |
| **`vfsd`** | Tier 110 | **可重建会话自愈（诚实边界）** | 旧 `sh` 因 FD 0 失效自然退出并经 `procd` 门铃通知 `init` → `init` 派生递增 `Epoch Badge` 冷装配新 `vfsd` → 三大 FS 后端识别新代次回收孤儿块 → `init` 重建 stdio 并拉起新 Shell | `src/user/srv/vfsd.c` · `src/abi/vfs_abi.h` |
| **`xv6fsd`** | Tier 120 | **根卷 WAL 自动自愈** | 根卷端点立即返回 `EIPC_DEAD` 并置 `ROOT_DOWN` → `init` 从内置 CPIO 原位重启 → `vfsd` 经统一异步事务路径原位重挂 `/` 并重放 WAL 与回收孤儿 inode，子挂载点存活 | `src/user/srv/xv6fsd.c` · `src/user/srv/xv6fs_log.c` |
| **`ext2d`** | Tier 120 | **可异步重挂 + 脏位自愈** | 唯一 `CAP_R` 关闭隔离故障 → `init` 原位重启 → `vfsd` 异步事务重挂 `/mnt` 并由 `s_state` 脏位触发 `ext2_fsck` 自愈；期间 `FAT32` 与根卷零中断 | `src/user/srv/ext2d.c` · `src/user/srv/vfs_mount.c` |
| **`fat32d`** | Tier 120 | **可异步重挂 + 脏位自愈** | 唯一 `CAP_R` 关闭隔离故障 → `init` 原位重启 → `vfsd` 异步事务重挂 `/fat` 并由 `FAT[1]` 脏位触发 `fat32_fsck` 自愈；期间 `ext2` 与根卷零中断 | `src/user/srv/fat32d.c` · `src/user/srv/vfs_mount.c` |
| **`consoled`** | Tier 120 | **零特权零反链透明自愈** | 零硬件特权且对 `vfsd` 零反向能力，原位重启经异步 `PING` 探活上线后规范输入/回显透明恢复，串口驱动 `uartd` 与文件系统零受影响 | `src/user/srv/consoled.c` · `src/abi/console_abi.h` |
| **`virtio_diskd`** | Tier 130 | **硬件 DMA 静默后透明自愈** | 内核调用 `hal_dev_quiesce_dma()`（RV64 复位 VirtIO-MMIO / LA64 清除 PCI Bus Master 并回读确认）→ 安全释放固定 `pmem` 页与回收 `VIRTIO0_IRQ`/`dev_map` → `init` 重启经 `PING` 上线，三卷透明恢复 | `src/user/srv/virtio_diskd.c` · `src/abi/blk_abi.h` |
| **`uartd`** | Tier 130 | **回收 IRQ 后透明自愈** | 内核回收 `UART0_IRQ` 与 `dev_map` 16550A MMIO 映射 → `init` 原位重启经 `PING` 恢复串口收发，且挂起 `read(0)` 不被误杀 | `src/user/srv/uartd.c` · `src/abi/uart_abi.h` |
| **`timerd`** | Tier 135 | **0-tick 瞬时自愈** | 退出时内核自动解绑 `SYS_timer_ctl` 并唤醒在途睡眠者 → `init` 以 0-tick 立即重建 `timerd` 并自动重装监管退避截止期 | `src/user/srv/timerd.c` · `src/kernel/core/timer.c` |
| **连杀熔断实验** | 推荐 `ext2d`/`fat32d`/`timerd` | **触发崩溃循环熔断保护** | 在 `SVC_RAPID_WINDOW_TICKS = 50`（5 s）窗口内连续崩溃超过 `5` 次，`init` 线性退避后主动关闭监管端点并输出 `crash loop detected, endpoint closed`，节点进入「已熔断」态而**内核、Shell 与其余卷全程正常** | `src/user/srv/init.c` |

> **熔断实验安全引导**：若用户选中 `consoled` / `uartd` / `vfsd` 点击「连杀测试崩溃熔断」，UI 明确提示关闭终端链路端点后当前会话需点击 `RESET` 恢复，并引导优先在 `ext2d` / `fat32d` 上直观体验「单服务熔断隔离、整机与其余卷照常运行」。

---

## 四、自控节奏的交互式图文导览（零语音 · 零强推节奏）

为降低微内核概念（`EIPC_TOPO`、`Badge`、无 IOMMU 硬件 DMA 静默、`Epoch` 代次重建、`AsyncCall` 并发等）的理解门槛，并彻底避免 TTS 朗读专业术语违和或音频节奏过快的问题，控制台摒弃自动朗读放映，改用 **8 步交互式图文导览（`GuidedTour.tsx` + `GuideDiagram.tsx`）**：

### 1. 主动入场、原位导览区、聚焦高亮框与 `0.3×` 慢动作模式
- **首次进入自然呈现 + 一键进入自由验证**：每次打开或刷新控制台均在 `MOD.A` 底部原位（`NodeDeck` 槽位）主动呈现 8 项「架构导览」面板与进度条，与上方 4 层拓扑图/各视图无缝衔接、绝不半遮挡任何拓扑卡片或右侧真实 QEMU 终端；随时可点击右上角「跳过导览 ✕」或按 `Esc` 立即切回节点控制栏与自由验证模式，之后随时可在顶栏点击「▸ 架构导览」重新展开。
- **实时聚焦高亮框（`GuideSpotlight`）**：每一步自动追踪真实拓扑节点/界面区域并套出博朗橙脉冲聚焦框与简洁信标（`pointer-events: none` 不阻挡交互）。
- **`0.3×` 慢动作观察模式**：顶栏、拓扑路径条与导览栏均提供同步的 **`1× / 0.3× 慢动作`** 切换，可将逐跳 IPC 接力动画（`280 ms → 900 ms/跳`）、故障/自愈脉冲（`560 ms → 1800 ms`）、恢复步骤高亮及多阶段演练节奏放慢呈现，同时保持所有实机 `wallMs`、`recoveryMs` 与客机 `ticks` 测量值 100% 原始真实。
- **同行技术简报风格与自控节奏**：左侧为精炼技术要点与实时阶段/验证回执，右侧为定制博朗风内联 SVG 原理配图，支持 `</>` 源码直达与 `←`/`→` 键盘切步，绝不定时自动翻页。

### 2. 八步导览路线
1. **Step 01 · 9 服务 DAG 与防死锁**：图解 10 核心进程（`init` + 9 服务）无环分层、`EIPC_TOPO` 单向截断与 `CAP_N` 异步通知，实机执行 `ps` 观察逐跳路径动画。
2. **Step 02 · 64b 切片 Badge 隔离**：图解内核盖戳 64 位逻辑切片 Badge（`BLK_SLICE_BADGE`），实机挂载三卷、写入校验文件并跨卷复制。
3. **Step 03 · 单服务故障自愈（`ext2d`）**：图解 `CAP_R` 隔离与脏位 `fsck`，实机强杀 `ext2d`，验证 `/fat` 零中断直读与 `/mnt` 异步事务重挂校验一致。
4. **Step 04 · 硬件 DMA 安全静默（`virtio_diskd`）**：按当前架构（RV64 MMIO / LA64 PCI）图解硬件停机回读门禁，实机强杀块驱动并验证三卷透明恢复。
5. **Step 05 · `init`/`procd` 防杀与 `vfsd` 跨代重建**：图解 `kkill()` 双 TCB 保护与 `vfs_client_epoch` 递增，实机先验证 `kill 1` 与 `kill <procd>` 均被拒绝、再强杀 `vfsd` 见证新 Shell 拉起。
6. **Step 06 · IPC 攻防与并发实验（视图 `04`）**：图解 3 项安全拦截与 `AsyncCall` 并发重叠，一键实机运行全部 5 项 `/ipcdemo` 实验并渲染泳道图。
7. **Step 07 · 实时体量与性能对比（视图 `03`）**：图解端到端加速归因与磁盘 ELF 9/9 门禁/LOC 实读机制，实机运行 `ext2` `vfsbench` 叠加橙色实测标记。
8. **Step 08 · 全员雪崩自愈与自由探索**：图解 8 可重启服务雪崩按层重建（`init` + `procd` 全程幸存）与 5 秒窗连杀熔断，一键实机触发「全服务雪崩自愈」并平滑交接至自由探索。

---

## 五、零内核污染实现架构与实机底层防坑设计

### 1. 目录规划与启动入口
控制台落地于独立目录 `web/`，并在顶层 `Makefile` 新增 `make web`（自动检测 `build/{riscv,loongarch}/` 预编译镜像与 Node.js `>= 20` 后启动服务，**不修改 `Dockerfile` 中 CI 共用的 `toolchain` 阶段**，保持 GitHub Actions 构建零额外耗时）：

```text
web/
├── package.json                # Vite + React + TypeScript + xterm.js + ws
├── server/
│   ├── index.ts                # HTTP 静态托管 + WebSocket PTY 桥接 + 只读源码/指标 API
│   ├── qemu-session.ts         # 隔离临时 fs.img 会话、单飞命令队列、UART 流控与进程组回收
│   ├── telemetry-parser.ts     # 零轮询串口事件解析器（init 重启、熔断、procdump、vfsbench、fsck）
│   ├── fs-bridge.ts            # 严格遵循 xv6 sh 词法的三卷文件读写/挂载/fsck 桥接层
│   ├── kernel-metrics.ts       # 纯 TypeScript ELF64 解析（.text/.symtab 9 规则门禁）与 src/kernel LOC 实时扫描
│   └── source-reader.ts        # 白名单只读读取 src/ 真实源码片段（严防路径越界）
└── src/
    ├── App.tsx                 # 顶部仪表栏（含慢动作与导览开关）+ 全高 MOD.A / MOD.B 工作区
    ├── components/
    │   ├── TopologyGraph.tsx   # 12 节点多级 DAG + 特权边界 + 协议/切片标签 + 逐跳 IPC 接力与慢动作回放
    │   ├── NodeDeck.tsx        # 12 节点诚实诊断与权限契约 + Kill / 熔断 / 全 8 服务雪崩自愈 / 源码入口
    │   ├── SourceDrawer.tsx    # 轻量化只读源码抽屉（直链 src/ 服务、ABI 与 HAL 源码）
    │   ├── TerminalPane.tsx    # xterm.js 暖炭色真实串口终端与快捷键帽
    │   ├── VolumeExplorer.tsx  # 02 视图：三卷状态卡（含在线强杀）+ 实机文件浏览器 + fsck
    │   ├── BenchmarkView.tsx   # 03 视图：实读 ELF/LOC + 双架构基准对比 + 实机 vfsbench + 4 项不变量验真
    │   ├── IpcLabView.tsx      # 04 视图：5 项 IPC 实机攻防/对比实验卡片 + SVG 泳道图
    │   ├── GuidedTour.tsx      # 原位架构导览区（无底栏、零遮挡拓扑）与实时聚焦高亮框
    │   └── GuideDiagram.tsx    # 8 幅定制博朗风内联 SVG 原理配图
    └── scenarios/
        └── guide.ts            # 8 步自控节奏导览剧本与按需触发的实机 QEMU 演示执行器
```

### 2. 直接源自 `ours/src/` 的 5 项底层防坑约束
1. **零轮询、零刷屏的真实 PID 追踪**：内核已彻底移除 `procdump()` 与 `proc::name`，改为冷启动首个 `$ ` 就绪时静默执行一次用户态 `ps`（经 `init` `srvlist` + `procd` `proclist` 聚合采集 10 核心进程与 `sh` PID，且等待 `$ ` 回执避免残留提示符污染终端），此后**100% 事件驱动**解析 `init.c` 的确定性输出（`init: restarted <svc> (pid <N>)`、`init: <svc> crash loop detected, endpoint closed`、`init: starting sh`）实时更新 PID、重启计数与宿主机恢复毫秒耗时；`MOD.B` 底部保留 `ps` 键帽供评委随时手动核对权威进程与服务目录。
2. **UART 缓冲与 `sh` `MAXPATH=512` 分块流控**：`uartd`（`RX_BUF_SZ = 1024 B`）、`consoled`（`INPUT_BUF_SIZE = 512 B`）与 `sh.c`（`MAXPATH = 512`）受限于串口 FIFO 与行缓冲容量。`qemu-session.ts` 统一使用单飞命令队列，程序化下发指令按 `24 B / 12 ms` 分块流控并等待精确 `$ ` 提示符回执，严防并发下发或长命令溢出丢字节；`kill vfsd` 后明确等待 `init: restarted vfsd` → `init: starting sh` → 新 `$ ` 完整闭环再释放队列。
3. **严格适配 xv6 `sh.c` 真实词法与安全写文件**：`src/user/bin/sh.c` 仅支持 `symbols = "<|>&;()"` 与 `MAXARGS = 10`，**不支持 `&&`、`>>` 及引号去壳**（`echo "abc"` 会将双引号一并写入文件）。因此：
   - 命令拼接严格使用 `;` 或逐条顺序执行，绝不使用 `&&` 或外壳引号；
   - `fs-bridge.ts` 对文件名与路径白名单校验（`^[A-Za-z0-9._/-]+$`）杜绝命令注入；
   - 文件内容写入采用 `cat > <path>` + 分块写入正文 + 发送 `Ctrl-D (\x04)` EOF（复用 `src/user/srv/consoled.c` 原生规范行规程），突破单行 128 B 与空格限制，且不新增任何客机工具。
4. **隔离临时磁盘副本与进程组清理**：每个 Web 会话按 [tests/runner/run_qemu_case.py](../tests/runner/run_qemu_case.py) 相同机制使用 `cp --reflink=auto` 生成独立临时 `fs.img` 副本，调用 `make -C src ARCH=<arch> CPUS=<N> qemu-prebuilt` 启动（默认 `3` 核，支持顶栏 `1/2/3/4/6/8` 核动态切换与 `POST /api/session/cpus`）；切换架构、核数、点击 `RESET` 或关闭浏览器/服务端时按进程组（PGID）彻底终止 QEMU 并回收临时镜像，绝不污染 `build/<arch>/fs.img` 或残留孤儿进程。
5. **只读源码安全边界与仓库门禁**：`source-reader.ts` 仅允许读取规范化路径位于 `src/` 内的只读源码文件；落地时保持 `python3 .github/scripts/check_repo.py` 与 `make verify-all` 全绿，新增源码遵循 BSD-2-Clause 并在 [compliance.md](compliance.md) 登记前端依赖。

---

## 六、分阶段实施与验收计划

1. **阶段 1 · 实机桥接与单测**：落地 `web/server/`（QEMU PTY 会话、隔离磁盘副本、UART 流控命令队列、零轮询事件解析器、`fs-bridge` 与白名单 `source-reader`），编写服务端单元测试并在 RV64 / LA64 实机跑通 `kill ext2d`、`kill virtio_diskd`、`kill vfsd`、`kill 1` 与熔断闭环。
2. **阶段 2 · 博朗仪表界面与 `01` 拓扑核心**：按定稿概念图落地顶部仪表栏、`MOD.A` 分层拓扑图谱（含因果 IPC 脉冲）、底部 `NodeDeck`、`SourceDrawer` 与 `MOD.B` 暖炭色 `xterm.js` 终端。
3. **阶段 3 · `02` 三卷与 `03` 性能验真**：落地三卷实机文件浏览器（含卷卡在线强杀与 `fsck` 保护演示）及双架构基线对比 + 实机 `vfsbench` + 4 项不变量一键验真。
4. **阶段 4 · 交互式图文导览与整体验收**：落地 8 步自控节奏图文引导框、8 幅定制 SVG 原理配图与按需实机演示执行器，补充 `make web` 入口与 `docs/compliance.md` 登记，完成双架构端到端浏览器实机验证与 `check_repo.py` 全绿收口。
