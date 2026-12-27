# 项目优势与创新点分析

- **项目名称：** HN-xv6（面向 RISC-V 64 与 LoongArch64 的 xv6 纯机制微内核）
- **参赛团队：** 胡闹 OS（苏莘岚、林梓森、罗康予，指导教师：李丁丁）
- **基线范围：** 基于 MIT `xv6-riscv rev5` 与 2026 北航扩展版（`xv6-vfs-hal`）完成微内核化重构的当前主线核心实现

## 1. 项目定位与总体优势

本项目在 MIT `xv6-riscv rev5` 与 2026 北航扩展版的基础上开展彻底的微内核化重构：内核保留进程调度、虚存、陷阱、时钟、纯 IPC 与最小设备授权等基础机制，将文件系统、VFS、块缓存、块驱动、串口和终端整体迁出内核，重构为由 `init` 监管的七个独立用户态常驻服务，同时支持 **RISC-V 64** 与 **LoongArch64** 双架构以及 **xv6fs**、**ext2**、**FAT32** 三类文件系统。

围绕微内核工程落地的三个核心命题——**内核应保留哪些机制**、**服务间如何凭最小权限通信并隔绝旧实例**、**服务崩溃后如何界定恢复与失效边界**——项目沉淀出五项核心设计特点与三项系统级工程贡献。

![图 1：微内核边界与用户态 I/O 服务栈](assets/advantage-boundary.svg)

*图 1：只读启动镜像、内核机制边界、`init` 监管关系和七个常驻服务的同步/异步通信方向。*

## 2. 五项核心设计特点

### 2.1 纯机制内核与自动化门禁守护的服务边界

**解决的问题。** 传统宏内核将文件系统、块缓存与驱动和调度、虚存放在同一特权地址空间内，边界主要依赖代码目录和人工约定；即便将业务搬到用户态，如果启动流程仍依赖磁盘上的服务二进制，或内核中仍残留后端符号，模块边界也很容易在后续迭代中被重新穿透。

**设计方案。** 内核仅保留进程调度、虚存、陷阱、IPC、抽象 ELF 装载以及设备/IRQ/DMA 授权等基础机制，将全部文件系统与常规外设驱动移入用户态。`init` 与七个常驻服务的 ELF 通过只读 `initramfs` 嵌入内核 `.rodata`，系统自举与服务原位重启均不依赖磁盘文件系统。用户态与内核之间通过平台无关的共享 ABI 和受控系统调用交互。

**实现亮点。** 只读嵌入式启动镜像、固定服务集合与自动化静态门禁共同把架构边界落成硬约束。`.github/scripts/check_repo.py` 持续校验三类红线：内核 IPC 源码不得包含文件系统或驱动头文件、共享 ABI 头文件不得混入架构条件编译或硬件物理地址常量、内核 ELF 中不得出现八类已迁出子系统的残留符号。

**源码锚点。** 服务只读 CPIO 镜像由 `src/Makefile` 以 `.incbin` 嵌入用户态 `init`，经 `init_load_service()`（[init_loader.c](../src/user/srv/init_loader.c#L167)）装载常驻服务，普通程序则由 `procd` 的 `handle_exec()`（[procd.c](../src/user/srv/procd.c#L1172)）流式装载；静态门禁规则见 [check_repo.py](../.github/scripts/check_repo.py#L75) 及同文件 `:222` 起。代表性提交包括 `3cf7290`（UART 能力与 IRQ 隔离）、`437be4e`/`ea01d04`（串口与终端迁移）、`c350c80`（块驱动迁移）与 `bb62c7b`（中心 VFS 服务）。

**设计边界。** 内核保留双架构 HAL、设备窗口白名单、IRQ 路由和 DMA 停机等硬件保护原语以支撑用户态驱动；只读 `initramfs` 嵌入使整体内核 ELF 文件体积大于基线，精简的是特权态核心代码段（`.text`）。

### 2.2 端点能力生命周期与调用期显式数据传递

**解决的问题。** 服务拆分为独立进程后，需要把“通信权限控制”和“缓冲区数据传递”清晰解耦；同时，当接收进程退出、执行 `exec` 或崩溃重启时，旧发送方仍可能持有旧句柄，若仅靠 PID 或长期共享页容易发生跨代串台。

**设计方案。** 系统采用 `CAP_R`、`CAP_W`、`CAP_N`、`CAP_GRANT_R`、`CAP_GRANT_W` 五类正交权限描述 IPC 端点权利，并规定每个端点同一时刻最多存在一个活动 `CAP_R` 接收者。接收权安装时分配单调递增的 `receiver_epoch`：当接收者执行新镜像或退出时，`ep_reset_receiver_image()` 推进代次、取消旧代次的定向内核 RPC、清零内核输入源计数并解绑 IRQ 路由；普通用户在途请求则在端点失去接收者时由 `ep_wake_dead_queues()` 立刻以 `EIPC_DEAD` 唤醒。回复身份由 `rcvid` 中的回复代次位与调用者 `ipc_caller_gen` 共同校验。`fork()` 仅继承数据面 `CAP_W`/`CAP_N` 与拓扑层级，`CAP_R` 及控制面授予权必须经显式能力注入交付。`init` 还为每次启动的 `vfsd` 分配递增的 VFS 会话 badge，与 `virtio_diskd` 用于分区隔离的磁盘卷 badge 各司其职。

**实现亮点。** 系统严格区分 **Capability Grant** 与 **Memory Grant**。前者负责端点能力授予（如启动期 `ipc_call_caps()` 配合父进程 `ipc_grant_cap()` 注入）；后者则是绑定单次调用的受控数据窗口——调用方通过 `ipc_call_grant()` 提交最多 4 个 grant 槽位，内核在调用方表中保存 `{ va, len, flags }`，服务端只收到槽位长度、标志与 `rcvid`，无法接触调用方虚地址，也无需跨地址空间映射；服务端调用 `ipc_grant_copy()` 时，由内核校验 `BLOCKED_REPLY` 状态、回复者身份、`ipc_caller_gen` 及槽位边界后直接完成跨页表复制（见图 2）。

**源码锚点。** `NIPC_GRANTS=4` 与权限/消息布局见 [ipc.h](../src/kernel/include/ipc.h#L8)；控制面创建与派生见 `sys_ipc_ep_create()`（[ipc.c](../src/kernel/ipc/ipc.c#L1320)）与 [check_cap_derive()](../src/kernel/ipc/ipc.c#L1361)；代次清理与 `fork` 继承见 `ep_reset_receiver_image()`（[ipc.c](../src/kernel/ipc/ipc.c#L804)）与 `ipc_proc_fork()`（同上 `:780`）；Memory Grant 校验与复制见 `do_ipc_send()`（`:940` 起）、`do_ipc_grant_copy()`（`:1556`）和 `do_ipc_grant_cap()`（`:1659`）。代表性提交包括 `40e403a`、`e82324c`、`3f7debe`/`255e313`、`3179106` 与 `239612b`，由 `ipctest` 覆盖权限、badge、`fork` 继承、多槽位 grant 守卫、`receiver_epoch` ABA 及 `CAP_R` 唯一性验证。

**设计边界。** `CAP_*` 专用于 IPC 端点通信权限，设备所有权、IRQ 与固定 DMA 页由独立的正交内核表管理；旧引用失效依托代次推进、句柄关闭与进程退出完成，不引入任意时刻的异步强制撤销（revoke）。

### 2.3 最小权限服务装配与同步 IPC 拓扑约束

**解决的问题。** 仅靠文档维护服务依赖 DAG 无法阻止运行中的下层服务反向同步调用上层，而启动阶段如果一次性赋予宽泛权限，最小权限原则也会落空。

**设计方案。** `init` 为每个服务维护纯控制面监管端点，拉起子进程时通过一次性 `boot_cli` 进入启动握手。子进程关闭其余继承能力后调用 `ipc_call_caps()` 阻塞在 `BLOCKED_REPLY`；`init` 核验身份后，在回复前依次写入一次性 Tier、分派设备与 IRQ 权限并通过 `ipc_grant_cap()` 注入最小端点能力，再回复并关闭引导端点。进入运行期后，内核在同步阻塞 IPC 路径强制校验 `caller_tier < receiver_tier`，违背层级方向时直接返回 `EIPC_TOPO` 截断。

**实现亮点。** 将“启动期最小权限注入”与“运行期同步拓扑检查”合二为一。当前服务定级为 `vfsd = 110`，`xv6fsd`/`ext2d`/`fat32d`/`consoled = 120`，`virtio_diskd`/`uartd = 130`，自然锁定 `vfsd → consoled → uartd` 与 `vfsd → 三个 fsd → virtio_diskd` 的单向同步调用链。Tier 一次性写入并跨 `fork` 继承，避免进程绕过层级；自底向上的异步事件则走独立的非阻塞 `CAP_N` 通知通路（见图 2）。

**源码锚点。** Tier 定义与引导握手见 [init.c](../src/user/srv/init.c#L43) 与 `spawn_service()`（`:306`）；写一次锁定见 `kproc_set_tier()`（[proc.c](../src/kernel/core/proc.c#L592)）；内核截断检查见 [ipc.c](../src/kernel/ipc/ipc.c#L542) 及发送路径 `:998`。代表性提交为 `3563e5a`、`ea01d04` 与 `0cdb524`，并由 `ipctest` 验证拓扑截断。

**设计边界。** Tier 是同步 IPC 依赖拓扑刻度，与进程调度优先级正交；无层级普通进程、非阻塞 `sys_ipc_notify()` 以及进程退出零入度后的 `ipc_kcall_teardown()` 均按各自规则运行。

### 2.4 无 IOMMU 条件下的设备授权与 DMA 生命周期管理

**解决的问题。** 块驱动与串口驱动迁出内核后，服务可以直接操作 MMIO 寄存器与 DMA 缓冲区。在无 IOMMU 硬件保护的平台上，一旦驱动异常退出或替换映像，若未先令硬件停机就释放物理页，野 DMA 极易破坏后续复用该页的内核或其他进程内存。

**设计方案。** 内核通过正交归属表独占管理 `UART0` 与 `BLK0` 设备权限，由 `init` 授予对应驱动。硬件 IRQ 默认拒绝，绑定前同时校验授权表、可委托范围与端点当前 epoch；MMIO 映射受 HAL 白名单限制；块驱动通过 `pmem_alloc()` 申请固定 DMA 页并按页构造 Scatter-Gather 链。进程退出时 `kexit()` 严格按序执行 `ipc_proc_clear_image()` → `ipc_proc_close_caps()` → `irq_proc_exit()` → `pmem_cleanup()` → `devmap_cleanup()` → `devmap_exit_cleanup()` → `proc_notify_exit()`；`pmem_cleanup()` 先调用 `hal_dev_quiesce_dma()` 确认设备静止，确认成功后才归还物理页（`do_free=1`），无法确认安全则清 PTE/TLB 并将物理页隔离保留（`do_free=0`）。`sys_pmem_free()` 释放单个映射时若检测到同一进程仍有其他活动 DMA 映射，也会跳过全局停机并隔离该页，避免打断设备上的其他在途传输。

**实现亮点。** 将设备所有权、IRQ 授权、MMIO 白名单、固定 DMA 页、退出停机与失败页隔离串成由内核强制执行的完整生命周期。RISC-V 路径写 VirtIO `status=0` 并栅栏回读确认，LoongArch 路径扫描 PCI ECAM（`0x1af4:0x1042`）清除 Bus Master 位并回读确认（见图 3）。

**源码锚点。** 设备授权与映射见 [devmap.c](../src/kernel/dev/devmap.c#L34) 与 `sys_dvmmap()`（`:230`）；IRQ 授权与退出清理见 [irq.c](../src/kernel/dev/irq.c#L59) 与 `irq_proc_exit()`（`:216`）；DMA 分配、释放与清理见 [pmem.c](../src/kernel/mm/pmem.c#L129)、`sys_pmem_free()`（`:197`）与 `pmem_cleanup()`（`:39`）；退出清理序见 [proc.c](../src/kernel/core/proc.c#L675)；双架构停机原语见 [riscv/hal.c](../src/kernel/arch/riscv/hal.c#L137) 与 [loongarch/hal.c](../src/kernel/arch/loongarch/hal.c#L223)；驱动侧 Scatter-Gather 见 [virtio_diskd.c](../src/user/srv/virtio_diskd.c#L691-L740)。代表性提交包括 `1ce018e`、`8f43e13` 与 `8626637`。

**设计边界。** 在无 IOMMU 平台上，内核依靠最小权限设备授权、退出前 `hal_dev_quiesce_dma()` 停机回读确认与失败隔离页防范释放后物理页被野 DMA 踩踏；在途磁盘写的数据落盘与一致性由上层文件系统 WAL / `fsck` 处理。

### 2.5 跨服务会话隔离与差异化故障恢复

**解决的问题。** 不同服务承载的状态持久性截然不同：文件系统后端崩溃时，`vfsd` 的挂载表与其余卷句柄仍完好；而 `vfsd` 自身崩溃时，其内存中的 FD 表、管道、工作目录和非根挂载表随之消失。如果把所有故障笼统包装成“透明恢复”，反而会掩盖状态边界。

**设计方案。** `init` 监控全部七个常驻服务退出：`note_child_exit()` 识别文件系统后端退出后向 `vfsd` 投递 `ROOT_DOWN` / `EXT2_DOWN` / `FAT32_DOWN` 事件；恢复调度通过 50 tick 窗口追踪连续崩溃次数，从第 2 次起执行 `(计数-1)*2` tick 线性退避，连续超过 5 次则关闭监管端点熔断。每次重启先完成 `spawn_service()` 最小能力握手，再通过临时 `CAP_W` 发送 `PING` 确认就绪，随后对已存活的 `vfsd` 发送对应 `RESTART` 通知。文件系统后端以 `init` 分配的递增 VFS 会话 badge 识别新旧 `vfsd` 实例，更高 badge 挂载时自动拆除旧会话并回收孤儿。`vfsd` 为每个挂载维护 generation：后端重启后先构建并提交挂载骨架计划（skeleton plan），成功后再推进代次使旧 FD 失效，失败则回滚保持 `dead`；根卷走 `vfs_remount_root()` 重放 WAL 并迁移活动子挂载，非根 ext2/FAT32 走 `vfs_recover_mount()` 并结合磁盘脏位触发 `fsck`。

**实现亮点。** 按故障对象和状态持久性清晰分级：后端崩溃时，可从磁盘与挂载树重建的元数据与嵌套挂载骨架自动恢复；`vfsd` 自身崩溃时，新实例自动重建根卷可用性，旧 FD、管道、cwd 与非根挂载按设计失效，非根卷通过重新 `mount` 恢复；驱动与终端服务（`virtio_diskd`、`uartd`、`consoled`）则在不影响 VFS 挂载代次的前提下原位恢复自身资源（见图 4）。

**源码锚点。** `init` 监管与退避熔断见 [init.c](../src/user/srv/init.c#L64) 与 `recover_one_service()`（`:633`）；会话校验见 [fs_server.c](../src/user/srv/fs_server.c#L114) 与 [fs_abi.h](../src/abi/fs_abi.h#L30)；挂载代次、根重挂与骨架提交见 [vfs_mount.c](../src/user/srv/vfs_mount.c#L72)、`:221`、`:414`、`:501`；三套后端自愈见 [xv6fs_log.c](../src/user/srv/xv6fs_log.c#L159)、[ext2d.c](../src/user/srv/ext2d.c#L1873) 与 [fat32d.c](../src/user/srv/fat32d.c#L1876)。代表性提交包括 `06b2904`、`423d708`、`a7f8872`、`04654eb`/`e6cf896`、`325d651`/`3502f0a` 与 `f31c52a`。

**设计边界。** VFS 的 skeleton `plan/commit` 保障内存挂载树与目录骨架的一致切换，磁盘持久化一致性由各后端的 WAL 或 `fsck` 分别负责；恢复失败时挂载保持 `dead` 并向调用方报错，显式卸载后的延迟 `RESTART` 不会误重建已卸载卷。

![图 2：端点 Capability、Memory Grant 与启动期能力装配](assets/advantage-ipc.svg)

*图 2：能力权限、调用期 Memory Grant 与一次性启动握手的职责分离。*

![图 3：设备授权与 DMA 生命周期](assets/advantage-dma.svg)

*图 3：无 IOMMU 条件下的设备/IRQ 授权、固定 DMA 页、退出静默与失败隔离。*

![图 4：跨服务故障恢复边界](assets/advantage-recovery.svg)

*图 4：后端崩溃、`vfsd` 崩溃与驱动/终端重启的分级恢复边界。*

## 3. 三项工程贡献

### 3.1 双架构、三类文件系统的完整用户态 I/O 服务栈

将文件系统和外设驱动全面迁出内核的同时保持双架构与全部原有语义兼容，难点不在于多拆几个进程，而在于让七个常驻服务在统一边界下长期稳定协同。

当前只读引导镜像封装 `init` 与七个常驻服务：`vfsd` 统一管理 FD、管道、挂载表与路径解析；`xv6fsd`、`ext2d`、`fat32d` 各自维护私有 `bcache`，通过统一的 15 类 `fs_abi` 操作与 `vfsd` 协作；`virtio_diskd` 同时适配 RISC-V VirtIO-MMIO 与 LoongArch VirtIO-PCI Modern，并依据磁盘卷 badge（`BLK_VOL_XV6`/`BLK_VOL_EXT2`/`BLK_VOL_FAT32`）强制隔离分区访问。三类文件系统保留契合自身格式的恢复路径：`xv6fsd` 执行 WAL 重放与孤儿 inode 回收，`ext2d` 依据 `s_state` 脏位触发 `ext2_fsck`，`fat32d` 依据 `FAT[1]` 洁净位触发 `fat32_fsck` 并同步更新 `FSInfo`。`consoled` 与 `uartd` 拆分为无特权行规程与独占硬件驱动。

核心实现见 [fs_server.c](../src/user/srv/fs_server.c#L288)、[fs_abi.h](../src/abi/fs_abi.h#L85)、[xv6fsd.c](../src/user/srv/xv6fsd.c#L50)、[ext2d.c](../src/user/srv/ext2d.c#L145)、[fat32d.c](../src/user/srv/fat32d.c#L139) 与 [virtio_diskd.c](../src/user/srv/virtio_diskd.c#L922)，静态门禁与双架构回归入口见 [check_repo.py](../.github/scripts/check_repo.py#L75) 与 [run_parallel.py](../tests/runner/run_parallel.py#L26)。

### 3.2 可重复的隔离故障注入与全栈恢复测试体系

服务化系统的恢复语义必须通过覆盖旧 FD、旧会话、嵌套挂载、磁盘孤儿、失败回滚与延迟通知的自动化故障注入来验证，且每场测试需要独立的磁盘副本避免状态污染。

`run_parallel.py` 统一编排双架构编译、静态门禁与并发 QEMU 测试，并为每次运行复制独立临时 `fs.img`。用户态测试在关键状态点主动终止目标服务：`svcrecovertest` 覆盖六类后端与驱动服务的崩溃重启、挂载回滚、延迟 `RESTART` 与清理态检查；`vfsrecovertest` 四轮强杀 `vfsd`，验证根卷重建、非根卷重挂、孤儿回收与旧 FD 失效；`vfsinflighttest` 与 `vfsfullwritetest` 覆盖阻塞管道读写中途服务崩溃；`fscktest` 以五阶段验证洁净检查、孤儿回收与脏位自愈。

核心测试源码见 [svcrecovertest.c](../src/user/tests/svcrecovertest.c#L206)、[vfsrecovertest.c](../src/user/tests/vfsrecovertest.c#L112)、[vfsinflighttest.c](../src/user/tests/vfsinflighttest.c#L428)、[vfsfullwritetest.c](../src/user/tests/vfsfullwritetest.c#L441) 与 [fscktest.c](../src/user/tests/fscktest.c#L154)，并发磁盘隔离见 [run_parallel.py](../tests/runner/run_parallel.py#L523) 与 [run_qemu_case.py](../tests/runner/run_qemu_case.py#L108)；`dvmmaptest` 与 `pmemtest` 则作为独立的权限验证程序按需手工或通过 Web 控制台运行。

### 3.3 微内核约束下的双架构性能与存储路径优化

用户态服务化引入了额外的 IPC 切换与跨进程拷贝，必须在虚存、陷入入口、块缓存与异步流水线上做系统级协同优化，才能在保持隔离边界的同时反超原有宏内核表现。

内核侧落地了原子 COW 引用计数、双架构硬件 ASID 与按核惰性 TLB/I-cache 同步、LoongArch 中断帧精简（省略被调用者保存寄存器，帧大小由 256 B 缩减至 160 B）、`uvmalloc`/`uvmunmap`/`uvmcopy` 的 L0 页表批量处理以及 `strvec_arena` 参数收集页；用户态与 IPC 侧落地了 `ipc_reply_recv` 合并陷入、每文件系统独立哈希 `bcache`、16 KiB 批量 I/O、WAL 连续写、延迟脏写回以及 `AsyncCall` 异步块流水线。

核心源码见 [kalloc.c](../src/kernel/mm/kalloc.c#L44)、[uvm.c](../src/kernel/mm/uvm.c#L61)、[sysproc.c](../src/kernel/core/sysproc.c#L186) 与 [bcache.c](../src/user/lib/bcache.c#L38)，双架构阶段性能对比见 [docs/benchmark.md](benchmark.md)（2026-12-22 基准报告 `7f7be24` vs 基线 `c4efc2f`）。

## 4. 成熟技术基线与本项目实现差异

微内核、Capability、WAL、fsck 等均属于操作系统领域的成熟思想，本项目的工程价值在于将它们清晰组合、落实为可检查的边界约束，并完整集成到双架构 xv6 体系中：

| 技术方向 | 成熟技术基础 | 本项目的具体实现 |
| :--- | :--- | :--- |
| 微内核服务化 | 将文件系统、驱动与系统服务拆分至独立进程，经消息通信协作 | 基于双架构 xv6 拆分出 `init` 与七个常驻服务，将引导 ELF 内嵌为只读 `initramfs`，由 `check_repo.py` 持续校验 IPC/ABI 纯洁性与 8 类内核禁用符号。 |
| Capability | 以不可伪造句柄表达访问权限，分离权限与对象 | `CAP_R`/`CAP_W`/`CAP_N`/`CAP_GRANT_R`/`CAP_GRANT_W` 严格限定为 IPC 端点权限，每端点最多一个活动 `CAP_R` 并配合 `receiver_epoch` 隔绝旧代次；VFS 会话 badge 与磁盘卷 badge 分属不同端点层次；设备与 IRQ 授权走独立正交内核表。 |
| IPC 数据传递 | 通过消息、共享内存或授权窗口跨进程传数据 | 同步与异步调用统一采用调用期 Memory Grant（最多 4 槽位），由内核校验回复身份与边界后直接跨页表复制，不向服务端暴露调用方 VA，与 Capability Grant 职责分离。 |
| 依赖拓扑（Tier） | 以分层或 DAG 约束调用方向 | 由 `init` 在子进程启动握手期间一次性写入 `topo_tier` 并跨 `fork` 继承，内核同步 IPC 路径以 `EIPC_TOPO` 截断逆向阻塞调用，异步通知保留独立非阻塞通路。 |
| WAL / fsck | 日志重放、脏位检测与文件系统修复 | `xv6fsd` 挂载时重放 WAL 并回收孤儿 inode；`ext2d` 检查 `s_state` 脏位触发 `fsck`；`fat32d` 检查 `FAT[1]` 洁净位触发 `fsck` 并更新 `FSInfo`，与 VFS 挂载恢复及会话 badge 联动。 |
| DMA quiesce | 释放缓冲前先停止设备 DMA 活动 | 将单设备所有权、IRQ 授权、MMIO 白名单、固定 DMA 页、退出停机回读确认与失败隔离页串联成内核强制路径，分别适配 RV64 VirtIO 复位与 LA64 PCI Bus Master 清除。 |
| 服务监管 | 由监管进程监测退出并按策略重启 | `init` 维护纯控制面监管端点，在 50 tick 窗口内执行线性退避与 5 次超限熔断；重启先完成最小权限握手与 `PING` 门控，再按服务类型触发对应恢复流程。 |
| 双架构 HAL | 以硬件抽象层隔离平台差异 | 同一套用户态服务栈与 `fs_abi` 原生支持 RISC-V 64 与 LoongArch64；HAL 封装设备枚举、MMIO 白名单、DMA 静默与中断控制器操作，虚存底层则配合共享 `uvm.c` 统一抽象 ASID 与 TLB/I-cache 同步。 |
| 协同性能优化 | 缓存、批处理与惰性失效等常规手段 | 针对服务化新增开销，组合原子 COW、ASID、惰性 I-cache、L0 批处理、`bcache` 哈希、批量 I/O、合并陷入与异步流水线，使端到端性能优于宏内核基线。 |

## 5. 架构取舍与设计边界

在微内核重构中，团队刻意避免过度设计，对每项核心机制都划定了清晰职责边界：

| 设计维度 | 工程取舍与边界 |
| :--- | :--- |
| 权限模型 | `CAP_*` 仅表达 IPC 端点权限，不引入任意时刻的异步 revoke；硬件设备与 IRQ 权限由独立内核表管理。 |
| 数据传递 | 采用内核受控复制的调用期 Memory Grant 而非跨进程持久共享内存，以可控的复制开销换取更清晰的地址空间隔离与生命周期安全。 |
| 拓扑与异步 | `topo_tier` 约束分层服务间的同步阻塞 IPC 方向，异步事件走非阻塞 `CAP_N` 通知；`AsyncCall` 通过静态槽池与每进程配额显式施加背压。 |
| 无 IOMMU 保护 | 结合单设备独占授权、退出前硬件 DMA 停机回读与失败隔离页防范释放后内存踩踏；在途磁盘写的一致性由上层文件系统 WAL / `fsck` 保障。 |
| 服务故障恢复 | 按状态持久性分级处理：后端崩溃原地恢复挂载与骨架，`vfsd` 崩溃重建根卷并显式失效旧 FD、管道、`cwd` 与非根挂载（非根卷需重新 `mount`）。 |

## 6. 总结

本项目的核心竞争力在于将微内核架构的职责边界、能力化 IPC 生命周期、单向同步拓扑、无 IOMMU 硬件资源清理以及跨服务分级恢复，全部落成了可阅读、可检查、可在双架构与三类文件系统上真实运行的工程实现，并配套隔离故障注入测试与综合性能优化，让教学级宏内核 xv6 演进为结构清晰、边界分明的双架构微内核系统。
