# 项目优势与创新点分析

- **项目名称：** HN-xv6（面向 RISC-V 64 与 LoongArch64 的 xv6 纯机制微内核）
- **参赛团队：** 胡闹 OS（苏莘岚、林梓森、罗康予，指导教师：李丁丁）
- **基线范围：** 基于 MIT `xv6-riscv rev5` 与 2026 北航扩展版（`xv6-vfs-hal`）完成微内核化重构的当前主线核心实现

## 1. 项目定位与总体优势

本项目在 MIT `xv6-riscv rev5` 与 2026 北航扩展版（`xv6-vfs-hal`）的基础上开展微内核化重构：内核只保留进程调度、虚存、陷阱、时钟、纯 IPC 与最小设备授权等基础机制，将文件系统、VFS、块缓存、块驱动、串口和终端整体迁出内核。

迁出的功能形成由 `init` 监管的九个常驻用户态服务：`procd`、`timerd`、`vfsd`、`xv6fsd`、`ext2d`、`fat32d`、`consoled`、`virtio_diskd` 与 `uartd`。`init` 作为独立 PID 1 负责启动装配和监管，不计入九个服务；九个常驻服务中，`procd` 不可被杀死或重启，其余八个服务可由 `init` 监督重启；`init` 与 `procd` 共同构成不可 kill、不可重启的 TCB。

内核 `.rodata` 仅内嵌 `init` ELF，九个常驻服务 ELF 打包为只读 `services.cpio`，由 `init` 用户态携带，常驻服务装载与重启不依赖磁盘文件系统；普通程序由 `procd` 流式装载。

系统同时支持 **RISC-V 64** 与 **LoongArch64** 双架构，以及 **xv6fs**、**ext2**、**FAT32** 三类文件系统。围绕微内核工程落地的三个核心命题——**内核应保留哪些机制**、**服务间如何凭最小权限通信并隔绝旧实例**、**服务崩溃后如何界定恢复与失效边界**——我们形成五项核心设计特点与三项系统级工程贡献。

下图给出上述内核边界与用户态服务栈的整体分工。

![图 1：微内核边界与用户态 I/O 服务栈](assets/advantage-boundary.svg)

*图 1：内核仅内嵌 `init` ELF，九个用户态服务随 `init` 携带，并由 `init` 装配与监管。*

## 2. 五项核心设计特点

### 2.1 纯机制内核与可检查的服务边界

**解决的问题。** 把文件系统与驱动迁出内核并不自动形成可靠边界：若内核仍残留后端符号、服务镜像依赖磁盘文件系统，或共享 ABI 混入硬件常量，模块边界会在迭代中被重新穿透。

**设计方案。** 内核只保留进程调度、虚存、陷阱、时钟、纯 IPC、抽象 ELF 装载以及设备/IRQ/DMA 授权等基础机制；`init` 是独立 PID 1，负责装载并监管九个常驻服务。内核 `.rodata` 仅内嵌 `init` ELF，九个服务 ELF 打包在只读 `services.cpio` 中，作为 `init` 用户态镜像组成部分携带；系统自举与常驻服务原位重启不依赖磁盘文件系统。

**关键实现。** `init_load_service()` 装载常驻服务，`procd` 的 `handle_exec()` 流式装载普通程序。固定服务集合与静态门禁把上述边界落成可检查约束：`.github/scripts/check_repo.py` 持续校验三类红线——内核 IPC 源码不得包含文件系统或驱动头文件；共享 ABI 头文件不得混入架构条件编译或硬件物理地址常量；内核 ELF 不得出现已迁出子系统的残留符号（按子系统分组共 9 条禁用符号规则）。

**设计边界。** 静态门禁只能约束显式符号与依赖，不能替代运行期测试。内核仍保留双架构 HAL、逻辑设备区域映射、IRQ 路由与 DMA quiesce 等保护原语。完整镜像包含 `init` 用户态启动镜像及其携带的只读服务 CPIO，体积大于最小宏内核基线；精简的是特权态核心代码与迁出的业务逻辑。

**关键实现见：** 服务 CPIO 与 `init` ELF 的构建嵌入（[src/Makefile](../src/Makefile#L207)、[src/Makefile](../src/Makefile#L244)）、[init_load_service()](../src/user/srv/init_loader.c#L167)、[handle_exec()](../src/user/srv/procd.c#L1172)，以及 [check_repo.py](../.github/scripts/check_repo.py#L78) 与 [check_kernel_ipc_purity()](../.github/scripts/check_repo.py#L230)。

### 2.2 端点能力、调用期数据窗与异步调用

**解决的问题。** 服务通信需同时限制端点权限、控制跨进程数据访问，并避免单次同步 IPC 阻塞整个服务路径；接收进程换映像或退出后，旧句柄还必须对旧实例失效。

**设计方案。** Capability、Memory Grant 与 AsyncCall 分别负责端点权限与代次、调用期数据窗、非阻塞请求状态；设备/IRQ 授权与固定 DMA 页由独立内核表管理，不属 IPC 能力。

**关键实现。**

- **Capability。** `CAP_R`、`CAP_W`、`CAP_N`、`CAP_GRANT_R`、`CAP_GRANT_W` 五类权利只描述 IPC 端点能力，不涉及设备、IRQ 或 DMA 授权。每个端点至多存在一个活动 `CAP_R`；接收者换映像或退出时 `receiver_epoch` 递增，旧代次回复和绑定随之失效，回复身份由 `rcvid` 的代次信息与调用者代次共同校验。`fork()` 只复制不含 `CAP_R`、`CAP_GRANT_R`、`CAP_GRANT_W` 的数据面能力并继承 `topo_tier`。`init` 为每次启动的 `vfsd` 分配递增 VFS 会话 badge，`virtio_diskd` 使用的磁盘切片 badge 则由 `BLK_SLICE_BADGE(base, count)` 绑定；两者处于不同端点层次，也都不是 `CAP_*` 权限位。
- **Memory Grant。** Capability Grant 负责端点权限授予；Memory Grant 在调用期间受控传递数据：调用方最多提交 4 个槽位，内核保存 `{ va, len, flags }`，服务端只收到槽位描述与 `rcvid`，不获得也不映射调用方 VA。同步调用与 `ipc_acall()` 异步调用都使用 Memory Grant，但内核校验的状态条件不同：同步路径检查调用者处于 `BLOCKED_REPLY`，异步路径检查槽位处于 `ASYNC_IN_SERVICE` 且未取消；两条路径都校验回复者身份、调用者代次以及槽位方向与边界。每进程 `mm_lock` 保护跨进程 Grant 复制、COW 与页表生命周期，涉及两个进程时按地址顺序加锁，它不是全局内核锁。
- **AsyncCall。** 调用方经 `ipc_acall()` 提交后，服务端处理期间保持 `ASYNC_IN_SERVICE`；处理完成后服务端调用 `ipc_reply()`，内核通过 `IPC_TAG_ASYNC` 门铃交付完成通知，调用方再用 `ipc_areap()` 成批收割并释放槽位。`IPC_RECV_EVENTS_ONLY` 支持只接收事件而不取普通请求。槽池按每进程 20 个配额管理：静态块共 16 槽，由 8 个常规槽和 8 个 OOM 保底槽组成；动态部分按需分配 4 KiB 页，页内槽位全部空闲时回收。

**设计边界。** Memory Grant 不是持久共享内存或能力句柄，调用结束即失效，完成门铃本身不承载业务数据；旧引用失效依靠代次推进、句柄关闭与进程退出，不提供任意时刻的通用异步撤销。Capability、Memory Grant、设备/IRQ 授权和固定 DMA 页不能互相替代，AsyncCall 槽位配额只提供有限背压，不承诺无界并发。

**关键实现见：** 权限与槽位定义（[ipc.h](../src/kernel/include/ipc.h#L8)、[param.h](../src/kernel/include/param.h#L24)）、[ipc_proc_fork()](../src/kernel/ipc/ipc.c#L1198)、[ep_reset_receiver_image()](../src/kernel/ipc/ipc.c#L1225)、[do_ipc_grant_copy()](../src/kernel/ipc/ipc.c#L2332)、[sys_ipc_acall()](../src/kernel/ipc/ipc.c#L2768)、[sys_ipc_areap()](../src/kernel/ipc/ipc.c#L2889) 与 [proc.h](../src/kernel/include/proc.h#L199)。

下图将上述三部分放在同一视图中，概括它们的职责关系。

![图 2：Capability、Memory Grant 与 AsyncCall](assets/advantage-ipc.svg)

*图 2：Capability、单次调用 Memory Grant、AsyncCall 槽池与预启动装配（CREATED / FROZEN）的职责分离。*

### 2.3 预启动装配（CREATED / FROZEN）与同步 IPC 拓扑约束

**解决的问题。** 启动阶段如果一次性授予宽泛权限，运行期再靠文档约定依赖方向，最小权限与调用拓扑都会落空。

**设计方案。** `init` 为每个服务维护声明式 `svc_manifest`，描述服务名、Tier、设备、私有权限、依赖关系、探活操作和端点能力模板。常驻服务在 CREATED 预启动状态按 `proc_create → init_load_service → proc_set_tier / proc_set_priv → ipc_cap_grant → proc_resume` 一次完成装配，进程开始执行前已具备最小权限，不依赖运行期阻塞握手。

**关键实现。** `ipc_cap_grant()` 只允许对处于预启动状态（CREATED / FROZEN）的子进程执行，并校验授予者所有权、系统调用掩码和派生关系。运行期同步阻塞 IPC 由内核检查 `caller_tier < receiver_tier`，逆向调用返回 `EIPC_TOPO`。Tier 不是调度优先级：`procd` 为 105，`vfsd` 为 110，`xv6fsd`、`ext2d`、`fat32d` 与 `consoled` 为 120，`virtio_diskd` 与 `uartd` 为 130，`timerd` 为 135，无层级进程为 0，由此锁定 `procd → vfsd → 文件系统/控制台 → 驱动/定时器` 的单向同步调用链；`timerd` 作为叶子服务可由各层调用。Tier 一次写入并跨 `fork` 继承。

**设计边界。** 自底向上的事件通过 `CAP_N` 通知走独立异步通路，不经过同步拓扑检查；但 `ipc_acall()` 发起的异步调用仍受同一拓扑约束。`svc_manifest` 静态固定能力集合，增加或调整服务时需同步更新清单、能力模板与依赖门控。

**关键实现见：** Tier 与清单定义（[init.c](../src/user/srv/init.c#L63)、[svc_manifest](../src/user/srv/init.c#L92)）、[spawn_service_process()](../src/user/srv/init.c#L722)、[kproc_set_tier()](../src/kernel/core/proc.c#L788)、[do_ipc_cap_grant()](../src/kernel/ipc/ipc.c#L2442) 与 [ipc_check_topo_locked()](../src/kernel/ipc/ipc.c#L1069)。

### 2.4 无 IOMMU 下的设备授权、逻辑区域映射与 DMA 生命周期

**解决的问题。** 用户态驱动需要直接操作 MMIO 和 DMA，但在无 IOMMU 平台上，如果驱动异常退出时未先停机就释放物理页，野 DMA 会破坏后续复用该页的内存；还必须明确设备与 IRQ 的获得资格和退出清理顺序。

**设计方案。** 内核以独立归属表管理设备与 IRQ，`init` 经服务清单授权；IRQ 默认拒绝，绑定前校验设备授权、可委托范围与接收端 epoch。驱动不接触物理地址，而通过逻辑设备区域使用 MMIO。RISC-V 使用固定 MMIO；LoongArch 启动时枚举 PCI ECAM，分配互不重叠的 BAR 窗口并只读映射 `PCI_CFG`，先使能 IO/MEM、保持 Bus Master 关闭，驱动完成区域映射和固定 DMA 页准备后再打开。

**关键实现。** 驱动通过 `devinfo()`、`dev_map()`、`dev_unmap()`、`dev_ctl()` 使用逻辑设备区域：`dev_map()` 返回专用高地址窗口 VA，`dev_ctl()` 仅允许设备所有者控制 Bus Master。进程退出按以下顺序清理：

1. 断开 IPC 与能力、释放 IRQ；
2. 对仍归该进程所有的设备执行 DMA quiesce；
3. 确认设备停止后，解除映射、立即释放固定页并回收页表与地址空间；
4. 归还设备所有权并通知监管者。

固定页清理与单页释放都直接释放，不作延迟保留。在途磁盘写的落盘与一致性由上层文件系统 WAL / `fsck` 处理。

**设计边界。** 若 quiesce 失败，失败设备位保留在 `claimed_devs` 中，设备进入 fail-stop 且不再分配；但映射和固定页仍会释放。无 IOMMU 时无法保证失败设备停止访问已释放物理页，fail-stop 只约束设备所有权，不等于物理内存隔离。

**关键实现见：** 逻辑区域与用户接口（[devdrv.h](../src/kernel/include/devdrv.h#L13)、[user.h](../src/user/lib/user.h#L140)）、[sys_dev_map()](../src/kernel/dev/devmap.c#L128)、[devmap_exit_cleanup()](../src/kernel/dev/devmap.c#L56)、[pmem_cleanup()](../src/kernel/mm/pmem.c#L40)、[kexit()](../src/kernel/core/proc.c#L1122)、[priv_release_locked()](../src/kernel/core/proc.c#L80)，以及双架构 HAL（[riscv/hal.c](../src/kernel/arch/riscv/hal.c#L150)、[loongarch/hal.c](../src/kernel/arch/loongarch/hal.c#L47)、[loongarch/hal.c](../src/kernel/arch/loongarch/hal.c#L443)）与 [virtio_diskd.c](../src/user/srv/virtio_diskd.c#L437)。

在说明设备授权与退出清理顺序后，下图给出对应的资源生命周期概览。

![图 3：逻辑设备区域映射与 DMA 生命周期](assets/advantage-dma.svg)

*图 3：逻辑设备区域映射、PCI BAR/ECAM、退出前 DMA quiesce 与设备所有权 fail-stop 边界。*

### 2.5 跨服务会话隔离与差异化故障恢复

**解决的问题。** 不同服务承载的状态持久性不同：文件系统后端崩溃时，`vfsd` 的挂载表与其余卷句柄仍然完好；`vfsd` 自身崩溃时，其内存中的 FD、管道、cwd 和非根挂载表一并消失。恢复机制须先区分哪些状态可由磁盘重建，哪些必须失效。

**设计方案。** 恢复按 `init` 监管、服务重启、后端挂载恢复与 VFS 会话恢复分层；`init`（独立 PID 1）与九个常驻服务中的 `procd` 不可 kill/重启，其余八个服务可重启。

**关键实现。**

1. **服务监管。** 服务退出按批收割，依赖未就绪时的探测期崩溃不累计为快速崩溃，运行期按窗口退避、超限熔断，`timerd` 享有退避豁免；重启服务通过异步探活后才向依赖服务发送 `RESTART`。
2. **后端崩溃而 `vfsd` 存活。** `vfsd` 只对仍为 `MOUNTED` 的挂载发起异步重挂，通过 `FS_OP_MOUNT` 请求并校验挂载状态与代次，再用 `vfs_skel_plan_build()` / `vfs_skel_plan_commit()` 切换内存挂载骨架。磁盘层自愈由各后端负责：`xv6fsd` 重放 WAL 并回收孤儿 inode，`ext2d` 和 `fat32d` 依据脏位或洁净位触发 `fsck`。
3. **`vfsd` 自身重启。** `init` 重新装载并启动新 `vfsd`，新进程只调用 `vfs_mount_root()` 自动挂载根文件系统，不扫描旧挂载表；旧 FD、管道、cwd、非根挂载和在途请求都会失效，旧会话能力句柄不可用。VFS 会话 badge 与后端会话合同用于区分新旧 `vfsd` 实例并回收孤儿。

**设计边界。** `plan/commit` 是内存挂载树和目录骨架的一致切换，不是磁盘事务；恢复失败时挂载保持或回退为 `dead`，显式卸载后的延迟 `RESTART` 不会误重建。根挂载重建不等于旧会话恢复，非根卷需上层重新 `mount()`。

**关键实现见：** [reap_service_exits()](../src/user/srv/init.c#L387)、[handle_probe_done()](../src/user/srv/init.c#L810)、[step_one_service()](../src/user/srv/init.c#L889)、会话合同与校验（[fs_abi.h](../src/abi/fs_abi.h#L35)、[fs_server.c](../src/user/srv/fs_server.c#L114)）、挂载恢复（[vfs_mount.c](../src/user/srv/vfs_mount.c#L108)、[vfs_mount.c](../src/user/srv/vfs_mount.c#L238)、[vfs_mount.c](../src/user/srv/vfs_mount.c#L369)）、[vfs_async_recover_mount()](../src/user/srv/vfs_async.c#L485)、[vfs_async.c](../src/user/srv/vfs_async.c#L693)、[vfsd.c](../src/user/srv/vfsd.c#L820)，以及后端自愈（[xv6fs_log.c](../src/user/srv/xv6fs_log.c#L198)、[ext2d.c](../src/user/srv/ext2d.c#L1984)、[fat32d.c](../src/user/srv/fat32d.c#L1964)）。

下图把上述两类故障的恢复范围放在同一视图中对照。

![图 4：跨服务故障恢复边界](assets/advantage-recovery.svg)

*图 4：八个可重启服务的监管边界、`vfsd` 存活时的后端挂载骨架恢复，以及 `vfsd` 自身重启后的旧会话失效边界。*

## 3. 三项工程贡献

### 3.1 双架构、三类文件系统的完整用户态 I/O 服务栈

把文件系统、块缓存、块驱动、串口与终端从内核迁出，难点不在增加若干用户态进程，而在于让它们在双架构与三类文件系统上共享同一套服务边界，同时保持原有进程与文件语义、设备访问路径和恢复职责清晰。为此，我们在 RISC-V 64 与 LoongArch64 上保持 xv6fs、ext2、FAT32 三类文件系统的语义兼容，使九个常驻服务在同一 ABI 下协同，形成完整的用户态 I/O 服务栈。

九个常驻服务中，`procd` 负责用户态进程管理与普通程序流式装载，`timerd` 提供定时器服务，其余七个核心服务构成用户态 I/O 服务栈：`vfsd` 统一管理 FD、管道、挂载表与路径解析；`xv6fsd`、`ext2d`、`fat32d` 各自维护私有 `bcache`，通过统一的 15 类 `fs_abi` 操作协作；`virtio_diskd` 同时适配 RISC-V VirtIO-MMIO 与 LoongArch VirtIO-PCI Modern，并以 `BLK_SLICE_BADGE(base, count)` 绑定的磁盘切片 badge 约束各文件系统服务可访问的磁盘范围；`uartd` 独占 `UART0` MMIO 与 IRQ，`consoled` 负责无特权行规程、挂起读请求和终端协议。三类后端分别保留 WAL 重放与孤儿 inode 回收、`s_state` 脏位 `fsck`、两套 FAT 洁净位 `fsck` 等自愈路径，其中 `fat32d` 的恢复路径会同步更新 `FSInfo`；VFS 控制台读写经异步提交与完成事件回收接入这一栈，避免 VFS 主循环被串口轮询阻塞，控制台读完成也不会被误判为文件系统故障。文件系统格式、块设备传输、终端行规程与自愈路径由此在统一服务边界下协同，而不是原有模块的简单进程拆分。

**核心实现见：** `fs_abi` 与切片 badge（[fs_abi.h](../src/abi/fs_abi.h#L90)、[blk_abi.h](../src/abi/blk_abi.h#L46)）、[resolve_volume()](../src/user/srv/virtio_diskd.c#L846)、后端恢复（[xv6fs_log.c](../src/user/srv/xv6fs_log.c#L198)、[ext2d.c](../src/user/srv/ext2d.c#L1984)、[fat32d.c](../src/user/srv/fat32d.c#L1964)）、[service_uart_hw()](../src/user/srv/uartd.c#L92)、[handle_read()](../src/user/srv/consoled.c#L369) 与 [pump_console_waiters()](../src/user/srv/vfs_fd.c#L551)。

### 3.2 可重复的隔离故障注入与全栈恢复测试体系

服务化系统的恢复语义难以靠零散的手工故障注入验证：测试需要覆盖服务重启、挂载回滚、延迟重启、并发恢复、旧会话失效、在途请求中断以及磁盘自愈，并保证多个 QEMU 用例之间的磁盘状态互不污染。为此，我们围绕双架构执行环境构建可重复的隔离故障注入体系，把服务恢复、会话失效、文件系统自愈和并发测试固化为可重复运行、可检查资源清理结果的故障场景。

`run_parallel.py` 编排双架构编译、静态门禁与并发 QEMU 测试，并为每次运行准备独立临时 `fs.img`；`run_qemu_case.py` 也准备临时磁盘副本，避免不同测试之间的磁盘状态污染。测试程序按故障对象分层：`svcrecovertest` 覆盖 `ext2d`、`fat32d`、`consoled`、`uartd`、`virtio_diskd`、`xv6fsd`、`timerd` 七个非 `vfsd` 服务的崩溃重启、挂载计划失败回滚、显式卸载后的延迟 `RESTART`、并发恢复与清理态；`vfsrecovertest` 以四次强杀 `vfsd` 覆盖根卷重建、重复恢复、孤儿回收与旧 FD 失效；`vfsinflighttest` 与 `vfsfullwritetest` 覆盖阻塞管道读写中途服务崩溃；`fscktest` 以五个阶段覆盖洁净检查、孤儿回收与脏位自愈。`dvmmaptest` 与 `pmemtest` 作为独立权限验证程序覆盖设备映射与固定 DMA 页权限，`ipcdemo` 提供可选演示；这些程序与 `cmds.sh` 套件清单、`src/Makefile` 编译项及并行运行脚本配合，构成从故障注入、恢复断言到资源清理的测试体系。

**核心实现见：** 测试源码（[svcrecovertest.c](../src/user/tests/svcrecovertest.c#L1568)、[vfsrecovertest.c](../src/user/tests/vfsrecovertest.c#L607)、[vfsinflighttest.c](../src/user/tests/vfsinflighttest.c#L478)、[vfsfullwritetest.c](../src/user/tests/vfsfullwritetest.c#L493)、[fscktest.c](../src/user/tests/fscktest.c#L455)）、套件清单（[tests/microkernel/cmds.sh](../tests/microkernel/cmds.sh#L1)、[tests/fsck/cmds.sh](../tests/fsck/cmds.sh#L1)）、[src/Makefile](../src/Makefile#L334)、[run_parallel.py](../tests/runner/run_parallel.py#L26) 与 [run_qemu_case.py](../tests/runner/run_qemu_case.py#L24)。

### 3.3 微内核约束下的双架构性能与存储路径优化

用户态服务化带来额外的 IPC 切换、跨进程数据复制与存储访问开销；若虚存、陷入入口、页表加载、块缓存和日志路径仍沿用教学内核的简单结构，这些固定成本会抵消服务化收益。因此，优化工作在内核、IPC、虚存和文件系统缓存等多个层次协同展开，目标是在不破坏服务隔离边界的前提下降低系统调用、内存管理和 I/O 路径上的开销。

内核侧包括原子 COW 引用计数、双架构硬件 ASID 与按核惰性 TLB/I-cache 同步、LoongArch 160 B 紧凑陷阱帧，以及 `uvmalloc`/`uvmunmap`/`uvmcopy` 的 L0 页表批量处理；用户态与 IPC 侧包括 `ipc_reply_recv` 合并、每文件系统独立哈希 `bcache`、最多 8 个块（8 KiB）的批量块 I/O、WAL 连续批量写、延迟脏写回，以及后续主线加入的 `AsyncCall` 异步块流水线和 `mm_lock` 对跨进程内存访问与页表生命周期的同步保护。这些优化不是孤立的微观代码调整，而是围绕微内核服务化引入的 IPC 切换、跨进程数据复制和存储访问开销，在内核、IPC、虚存和文件系统缓存等层次协同展开。

**核心实现见：** [kalloc.c](../src/kernel/mm/kalloc.c#L44)、[uvm.c](../src/kernel/mm/uvm.c#L17)、[uvm.c](../src/kernel/mm/uvm.c#L215)、[kernelvec.S](../src/kernel/arch/loongarch/kernelvec.S#L7)、[ipc.c](../src/kernel/ipc/ipc.c#L2597)、[bcache.c](../src/user/lib/bcache.c#L38)、[bcache.c](../src/user/lib/bcache.c#L86)、[xv6fs_log.c](../src/user/srv/xv6fs_log.c#L84)；阶段性能对比见 [docs/benchmark.md](benchmark.md)（2026-12-27，微内核提交 `d1df3cb` 与宏内核基线 `c4efc2f`）。

## 4. 成熟技术基线与本项目实现差异

微内核、Capability、WAL、fsck 等均属于操作系统领域的成熟思想；我们的工程价值在于把这些机制组合成可检查的边界，并完整集成到双架构 xv6 体系中：

| 技术方向 | 成熟技术基础 | 本项目的具体实现 |
| :--- | :--- | :--- |
| 微内核服务化 | 服务拆分至独立进程，经消息通信协作 | 独立 PID 1 `init` 与九个常驻服务；内核仅内嵌 `init` ELF，`services.cpio` 由 `init` 携带；静态门禁含 9 条禁用符号规则。 |
| Capability | 以不可伪造句柄表达访问权限 | `CAP_*` 仅限 IPC 端点权限；单活动 `CAP_R` 配合 `receiver_epoch`；`fork` 只继承数据面能力；VFS 会话与磁盘切片 badge 分层；设备/IRQ 走独立表。 |
| IPC 数据传递 | 以消息或受控授权窗口跨进程传递数据 | 调用期 Memory Grant（最多 4 槽）不向服务端映射调用方 VA；同步检查 `BLOCKED_REPLY`，异步检查 `ASYNC_IN_SERVICE` 与未取消状态。 |
| 异步 IPC 与背压 | 以非阻塞请求、完成事件和队列配额控制并发 | `ipc_acall()`/`ipc_reply()`/`ipc_areap()` 与 `IPC_TAG_ASYNC` 分离请求和完成；每进程配额 20，静态 16 槽含 8 个 OOM 保底槽，动态 4 KiB 页按需分配回收。 |
| 依赖拓扑（Tier） | 以分层或 DAG 约束调用方向 | `svc_manifest` 在 CREATED 预启动期完成装配；Tier 为 105/110/120/130/135；同步 IPC 与 `ipc_acall()` 受拓扑检查，`CAP_N` 通知独立。 |
| WAL / fsck | 日志重放、脏位检测与文件系统修复 | `xv6fsd` 重放 WAL 并回收孤儿；`ext2d` 按 `s_state` 触发 `fsck`；`fat32d` 按两套 FAT 洁净位触发 `fsck` 并更新 `FSInfo`；磁盘切片 badge 与会话 badge 联动恢复。 |
| DMA quiesce | 在释放缓冲前停止设备 DMA 活动 | 逻辑区域映射覆盖 RISC-V 固定 MMIO 与 LoongArch ECAM/非重叠 BAR；退出先 quiesce 再释放，失败仅保留 `claimed_devs` 所有权（fail-stop），无 IOMMU 不承诺物理内存隔离。 |
| 服务监管 | 由监管进程监测退出并按策略重启 | `init` 监管八个可重启服务，`init`/`procd` 为 TCB；批量收割、退避熔断与异步探活；后端崩溃仅重挂 `MOUNTED`，`vfsd` 重启只挂根，旧 FD/pipe/cwd/非根挂载失效。 |
| 双架构 HAL | 以硬件抽象层隔离平台差异 | 同一服务栈与 `fs_abi` 支持双架构；HAL 封装设备枚举、逻辑区域、IRQ 路由与 DMA quiesce；`uvm.c` 统一 ASID、TLB/I-cache 与页表操作。 |
| 协同性能优化 | 缓存、批处理与惰性失效等常规手段 | 组合 COW、ASID、惰性 TLB/I-cache、L0 批处理、`bcache`、8 块批量 I/O、WAL 连续写、`ipc_reply_recv` 与 `AsyncCall`/`mm_lock`；历史基准不是当前结论。 |

## 5. 架构取舍与跨模块边界

| 设计维度 | 工程取舍与边界 |
| :--- | :--- |
| 机制职责 | IPC Capability、Memory Grant、设备/IRQ 与固定 DMA 页分别管理，互不替代；Memory Grant 仅绑定单次调用，不提供持久共享内存或通用异步撤销。 |
| 无 IOMMU 安全 | 退出时先 quiesce 再释放；quiesce 失败只保留设备所有权并进入 fail-stop，映射和固定页仍释放，不能承诺失败后的物理内存隔离；磁盘一致性交由文件系统 WAL/`fsck`。 |
| 状态与恢复 | `vfsd` 存活时只对 `MOUNTED` 挂载执行内存骨架恢复；`vfsd` 自身重启只自动重建根卷，旧会话状态与非根挂载不恢复；骨架 `plan/commit` 不是磁盘事务。 |
| 异步与集成 | AsyncCall 以有限槽位和每进程配额提供背压，完成门铃不承载业务数据；控制台读写异步化不改变行规程职责，也不把读完成当作文件系统故障。 |

## 6. 总结

本项目围绕微内核职责边界、能力化 IPC、无 IOMMU 设备生命周期和差异化故障恢复，落实了可检查、可维护的双架构实现，并在 RISC-V 64 与 LoongArch64、三类文件系统和九个常驻服务上完成系统集成。
