// SPDX-License-Identifier: BSD-2-Clause
// Hardware platform metadata, 10-process service diagnostics (init + 9 services),
// curated src/ source map, capability contracts, and dual-arch benchmark baselines.

import type {
  Arch,
  InvariantTestId,
  IpcLabCaseId,
  SelectableNodeId,
  ServiceId,
} from './protocol.js';

// ---- Platform Profiles & Format Helpers ----

export interface ArchProfile {
  id: Arch;
  shortLabel: 'RV64' | 'LA64';
  fullName: string;
  mmu: string;
  blkBus: string;
  irqCtrl: string;
  memory: string;
  dmaQuiesceShort: string;
  dmaQuiesceDetail: string;
  virtioSubtitle: string;
  kernelBanner: string;
  halFile: string;
  halQuiesceLine: number;
}

/**
 * Immutable historical monolithic baseline (Git commit c4efc2f, before microkernel split).
 * Current kernel LOC and ELF .text/.symtab metrics are ALWAYS read live on disk by
 * web/server/kernel-metrics.ts — never hardcoded in catalog.ts.
 */
export const MONOLITHIC_BASELINE = {
  commit: 'c4efc2f',
  sourceFiles: 45,
  sourceLines: 10884,
  textBytes: {
    riscv: 53248, // 52.0 KiB (readelf -SW .text at c4efc2f)
    loongarch: 81920, // 80.0 KiB (readelf -SW .text at c4efc2f)
  },
} as const;

export function formatKib(bytes: number): string {
  return `${(bytes / 1024).toFixed(1)} KiB`;
}

export function formatSignedPct(pct: number): string {
  if (Math.abs(pct) < 0.05) return '0.0%';
  return `${pct > 0 ? '+' : ''}${pct.toFixed(1)}%`;
}

export const ARCH_PROFILES: Record<Arch, ArchProfile> = {
  riscv: {
    id: 'riscv',
    shortLabel: 'RV64',
    fullName: 'RISC-V 64',
    mmu: 'Sv39 3级页表',
    blkBus: 'VirtIO-MMIO v2',
    irqCtrl: 'PLIC',
    memory: '128M',
    dmaQuiesceShort: 'MMIO Status=0 回读确认',
    dmaQuiesceDetail: '写入 VirtIO-MMIO Status=0 并经 io_fence() 回读确认停机',
    virtioSubtitle: '无缓存 VirtIO-MMIO v2 · 64b Slice 隔离 · dev_map / pmem',
    kernelBanner: '纯机制微内核 TCB · RISC-V Sv39 & LoongArch64 4级页表 双架构 HAL',
    halFile: 'src/kernel/arch/riscv/hal.c',
    halQuiesceLine: 150,
  },
  loongarch: {
    id: 'loongarch',
    shortLabel: 'LA64',
    fullName: 'LoongArch64',
    mmu: '4级页表',
    blkBus: 'VirtIO-PCI Modern',
    irqCtrl: 'EXTIOI',
    memory: '1G',
    dmaQuiesceShort: 'PCI BM=0 回读确认',
    dmaQuiesceDetail: '内核经静态 PCI ECAM 清除 PCI_COMMAND_MASTER 位并经 io_fence() 回读确认停机',
    virtioSubtitle: '无缓存 VirtIO-PCI Modern · 64b Slice 隔离 · dev_map / dev_ctl',
    kernelBanner: '纯机制微内核 TCB · LoongArch64 4级页表 & RISC-V Sv39 双架构 HAL',
    halFile: 'src/kernel/arch/loongarch/hal.c',
    halQuiesceLine: 443,
  },
};

// ---- Source Links & Service Diagnostic Catalog (PID 1 init + 9 CPIO services) ----

export interface SourceLink {
  label: string;
  path: string;
  highlightStart: number;
  highlightEnd: number;
  anchor?: string;
  spanLines?: number;
  note: string;
}

export interface ServiceMetadata {
  id: ServiceId;
  displayName: string;
  tier: number;
  tierLabel: string;
  canRecoverLabel: string;
  canRecoverTone: 'ok' | 'warn' | 'protected';
  ipcBoundary: string;
  gateTitle: string;
  gateText: (arch: Arch) => string;
  recoverySteps: string[];
  crashLoopSafe: boolean;
  crashLoopWarning?: string;
  sources: (arch: Arch) => SourceLink[];
}

export const SERVICE_CATALOG: Record<ServiceId, ServiceMetadata> = {
  init: {
    id: 'init',
    displayName: 'init',
    tier: 0,
    tierLabel: 'Tier 0 (PID 1)',
    canRecoverLabel: '内核防杀保护（拒绝终止）',
    canRecoverTone: 'protected',
    ipcBoundary: '纯控制面 CAP_GRANT_R|W · srvd 只读目录',
    gateTitle: '内核根进程保护',
    gateText: () => 'kkill() 显式拒绝 p == initproc',
    recoverySteps: ['收到 kill 1', 'kkill() TCB 判据拦截', '返回 -1 保持原 PID 1'],
    crashLoopSafe: false,
    crashLoopWarning: 'PID 1 受内核 kkill() 硬保护，无法被杀死或触发崩溃熔断。',
    sources: () => [
      {
        label: 'init.c · 事件驱动监管与退避熔断',
        path: 'src/user/srv/init.c',
        highlightStart: 889,
        highlightEnd: 966,
        anchor: 'step_one_service(',
        spanLines: 78,
        note: 'step_one_service() 基于 timerd 退避与异步 SVC_PROBING 探活驱动 9 服务重启与 5s/5次 崩溃熔断',
      },
      {
        label: 'proc.c · PID 1 与 procd 防杀边界',
        path: 'src/kernel/core/proc.c',
        highlightStart: 1429,
        highlightEnd: 1456,
        anchor: 'kkill(int pid)',
        spanLines: 28,
        note: 'kkill() 显式拒绝终止 initproc 与 SYSCALL_MASK_PM (procd)，守住用户态控制面 TCB',
      },
    ],
  },
  procd: {
    id: 'procd',
    displayName: 'procd',
    tier: 105,
    tierLabel: 'Tier 105 (用户态 TCB)',
    canRecoverLabel: '内核防杀保护（用户态 TCB）',
    canRecoverTone: 'protected',
    ipcBoundary: 'pm_abi · VFS_BADGE_PM · CAP_N → init',
    gateTitle: '控制面 TCB 保护',
    gateText: () => 'SYSCALL_MASK_PM · kkill() 显式防杀',
    recoverySteps: ['收到 kill <procd>', 'kkill() TCB 判据拦截', '返回 -1 保持原 PID'],
    crashLoopSafe: false,
    crashLoopWarning:
      'procd 持有 SYSCALL_MASK_PM 并托管全部易失 POSIX 用户进程树，与 PID 1 同属不可杀用户态 TCB。',
    sources: () => [
      {
        label: 'procd.c · 原子 FROZEN 装配 (fork / proc_fork_cfg)',
        path: 'src/user/srv/procd.c',
        highlightStart: 1055,
        highlightEnd: 1125,
        anchor: 'handle_fork(',
        spanLines: 70,
        note: '在 FROZEN 冻结窗内完成子进程创建、Tier 锁定与具名能力注入，彻底消除跨 fork 泄露',
      },
      {
        label: 'procd.c · 流式 ELF64 point_of_no_return 装载',
        path: 'src/user/srv/procd.c',
        highlightStart: 1172,
        highlightEnd: 1240,
        anchor: 'handle_exec(',
        spanLines: 68,
        note: '通过非阻塞 AsyncCall 向 vfsd 流式读取 ELF64 并在用户态完成页映射与 exec 提交，内核零 exec.c',
      },
      {
        label: 'pm_abi.h · 进程管理与任务装配协议',
        path: 'src/abi/pm_abi.h',
        highlightStart: 1,
        highlightEnd: 55,
        anchor: 'CAP_NAME_PROCD',
        spanLines: 55,
        note: '定义 PM_OP_FORK / EXEC / WAIT / KILL / PROCLIST 与 struct proc_priv 统一特权描述符',
      },
    ],
  },
  vfsd: {
    id: 'vfsd',
    displayName: 'vfsd',
    tier: 110,
    tierLabel: 'Tier 110',
    canRecoverLabel: '重建会话自愈（诚实边界）',
    canRecoverTone: 'warn',
    ipcBoundary: 'vfs_abi · 单调 Epoch Badge · 零 procd 能力',
    gateTitle: '跨代重建与 ETXTBSY',
    gateText: () => '递增 Epoch 回收孤儿 · 4K 页池',
    recoverySteps: ['EIPC_DEAD', '旧 sh 退出', '递增 Epoch 重启', '回收孤儿块', '拉起新 sh'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对 vfsd 触发连杀熔断将关闭统一 VFS 端点并中断当前 Shell 会话，需点击右侧 RESET 冷重启恢复。建议优先在 ext2d / fat32d / timerd 上体验单服务熔断隔离。',
    sources: () => [
      {
        label: 'vfsd.c · 主循环与 4K 页池化服务',
        path: 'src/user/srv/vfsd.c',
        highlightStart: 804,
        highlightEnd: 864,
        anchor: 'main(void)',
        spanLines: 60,
        note: 'vfsd 以 4 KiB 页分块池托管动态 FD/管道/请求队列，完全脱离内核逆向回调，仅单向下行调用后端与 consoled',
      },
      {
        label: 'vfs_async.c · AsyncCall 非阻塞调度',
        path: 'src/user/srv/vfs_async.c',
        highlightStart: 145,
        highlightEnd: 203,
        anchor: 'async_acall_simple(',
        spanLines: 58,
        note: '通过单线程 AsyncCall (ipc_acall/ipc_areap) 解耦后端读写、挂载、自动重挂与控制台 1-RX/1-TX 通道',
      },
      {
        label: 'vfs_abi.h · 统一 VFS 协议',
        path: 'src/abi/vfs_abi.h',
        highlightStart: 1,
        highlightEnd: 40,
        anchor: 'CAP_NAME_VFSD',
        spanLines: 40,
        note: '纯机制定宽 IPC ABI，不含任何架构地址与条件编译',
      },
      {
        label: 'init.c · 声明式清单冷装配与 Epoch 递增',
        path: 'src/user/srv/init.c',
        highlightStart: 722,
        highlightEnd: 794,
        anchor: 'spawn_service_process(',
        spanLines: 72,
        note: 'init 按声明式 svc_manifest 表冷创建 FROZEN 服务并递增 vfs_client_epoch，ext2d/fat32d 标为 CAP_TMPL_OPT',
      },
    ],
  },
  xv6fsd: {
    id: 'xv6fsd',
    displayName: 'xv6fsd',
    tier: 120,
    tierLabel: 'Tier 120',
    canRecoverLabel: '根卷 WAL 自动自愈',
    canRecoverTone: 'ok',
    ipcBoundary: 'fs_abi · 64b Slice: XV6',
    gateTitle: '根卷一致性门禁',
    gateText: () => 'WAL 重放 + 统一异步重挂',
    recoverySteps: ['ROOT_DOWN', 'init CPIO 原位重启', 'vfsd 异步重挂 /', 'WAL 重放', '子挂载存活'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对根卷服务 xv6fsd 触发熔断将导致根文件系统不可用，需点击 RESET 恢复。建议优先在 ext2d / fat32d 上体验单卷熔断隔离。',
    sources: () => [
      {
        label: 'xv6fsd.c · 根卷后端入口',
        path: 'src/user/srv/xv6fsd.c',
        highlightStart: 1424,
        highlightEnd: 1454,
        anchor: 'static const struct fs_ops xv6_ops',
        spanLines: 30,
        note: '通过带 BLK_SLICE_BADGE(0, FSSIZE) 的 CAP_W 向下调用 virtio_diskd，支持异步块管线与私有 bcache',
      },
      {
        label: 'xv6fs_log.c · WAL 崩溃恢复',
        path: 'src/user/srv/xv6fs_log.c',
        highlightStart: 170,
        highlightEnd: 220,
        anchor: 'xv6_log_init(',
        spanLines: 50,
        note: '用户态预写日志初始化重放与待恢复事务提交逻辑',
      },
    ],
  },
  ext2d: {
    id: 'ext2d',
    displayName: 'ext2d',
    tier: 120,
    tierLabel: 'Tier 120',
    canRecoverLabel: '自动重挂 + 脏位自愈',
    canRecoverTone: 'ok',
    ipcBoundary: 'fs_abi · 64b Slice: EXT2',
    gateTitle: '磁盘一致性门禁',
    gateText: () => 's_state 脏位触发 ext2_fsck',
    recoverySteps: ['CAP_R 关闭隔离', 'init 原位重启', '异步事务重挂 /mnt', 's_state fsck 自愈'],
    crashLoopSafe: true,
    sources: () => [
      {
        label: 'ext2d.c · ext2 后端入口',
        path: 'src/user/srv/ext2d.c',
        highlightStart: 2704,
        highlightEnd: 2734,
        anchor: 'static const struct fs_ops ext2_ops',
        spanLines: 31,
        note: '独立地址空间与 128 块私有 LRU bcache，通过 64 位 BLK_SLICE_BADGE(FSSIZE, EXT2SIZE) 隔离',
      },
      {
        label: 'vfs_mount.c · 统一根/非根事务式异步重挂',
        path: 'src/user/srv/vfs_mount.c',
        highlightStart: 369,
        highlightEnd: 438,
        anchor: 'vfs_recover_finish(',
        spanLines: 70,
        note: 'vfs_recover_finish() 统一处理根卷与非根卷的事务式自动重挂、cwd 迁移与失败完整回滚',
      },
    ],
  },
  fat32d: {
    id: 'fat32d',
    displayName: 'fat32d',
    tier: 120,
    tierLabel: 'Tier 120',
    canRecoverLabel: '自动重挂 + 脏位自愈',
    canRecoverTone: 'ok',
    ipcBoundary: 'fs_abi · 64b Slice: FAT32',
    gateTitle: '磁盘一致性门禁',
    gateText: () => 'FAT[1] 脏位触发 fat32_fsck',
    recoverySteps: ['CAP_R 关闭隔离', 'init 原位重启', '异步事务重挂 /fat', 'FAT[1] fsck 自愈'],
    crashLoopSafe: true,
    sources: () => [
      {
        label: 'fat32d.c · FAT32/LFN 后端入口',
        path: 'src/user/srv/fat32d.c',
        highlightStart: 2693,
        highlightEnd: 2723,
        anchor: 'static const struct fs_ops fat32_ops',
        spanLines: 31,
        note: '支持 LFN 长文件名与独立 128 块 bcache，通过 64 位 BLK_SLICE_BADGE(FAT32START, 0) 严格切片隔离',
      },
      {
        label: 'vfs_mount.c · 统一根/非根事务式异步重挂',
        path: 'src/user/srv/vfs_mount.c',
        highlightStart: 369,
        highlightEnd: 438,
        anchor: 'vfs_recover_finish(',
        spanLines: 70,
        note: '非根卷后端重启后的非阻塞事务重挂、嵌套骨架迁移与失败回滚保护',
      },
    ],
  },
  consoled: {
    id: 'consoled',
    displayName: 'consoled',
    tier: 120,
    tierLabel: 'Tier 120',
    canRecoverLabel: '零特权透明自愈',
    canRecoverTone: 'ok',
    ipcBoundary: 'console_abi · 零反向能力 (纯下行 AsyncCall)',
    gateTitle: '最小权限边界',
    gateText: () => '零 MMIO / 零 IRQ / 零 vfsd 能力',
    recoverySteps: ['CAP_R 关闭', 'init 原位重启', 'PING 探活就绪', '规范行规程恢复'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对 consoled 触发连杀熔断会永久关闭终端输入行规程端点，当前交互需点击 RESET 恢复。建议优先在 ext2d / fat32d 上体验单服务熔断隔离。',
    sources: () => [
      {
        label: 'consoled.c · 行规程与零反向能力异步收发',
        path: 'src/user/srv/consoled.c',
        highlightStart: 82,
        highlightEnd: 152,
        anchor: 'process_rx_char(',
        spanLines: 70,
        note: '处理退格/Ctrl-U/Ctrl-D EOF 规范行规程，通过单槽延迟应答承接 vfsd AsyncCall，对 vfsd 零反向能力',
      },
      {
        label: 'console_abi.h · 终端与分层通知协议',
        path: 'src/abi/console_abi.h',
        highlightStart: 1,
        highlightEnd: 20,
        anchor: 'CAP_NAME_CONSOLED',
        spanLines: 20,
        note: '定义 CONSOLE_OP_READ/WRITE 与分层生命周期通知（UART_DOWN/RESTART 仅投递 consoled）',
      },
    ],
  },
  virtio_diskd: {
    id: 'virtio_diskd',
    displayName: 'virtio_diskd',
    tier: 130,
    tierLabel: 'Tier 130',
    canRecoverLabel: '硬件 DMA 静默后透明自愈',
    canRecoverTone: 'ok',
    ipcBoundary: 'blk_abi · 64b Slice Badge (零 FS 耦合)',
    gateTitle: '硬件 DMA 门禁',
    gateText: (arch) => ARCH_PROFILES[arch].dmaQuiesceShort,
    recoverySteps: ['EIPC_DEAD', 'HAL DMA 静默', '回收 IRQ/dev_map/pmem', 'PING 上线'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对块设备驱动 virtio_diskd 触发熔断将使所有磁盘卷不可访问，需点击 RESET 恢复。建议优先在 ext2d / fat32d 上体验单服务熔断隔离。',
    sources: (arch) => [
      {
        label: `hal.c (${ARCH_PROFILES[arch].shortLabel}) · 硬件 DMA 静默回读`,
        path: ARCH_PROFILES[arch].halFile,
        highlightStart: ARCH_PROFILES[arch].halQuiesceLine,
        highlightEnd: ARCH_PROFILES[arch].halQuiesceLine + 24,
        anchor: 'hal_dev_quiesce_dma(',
        spanLines: 24,
        note: ARCH_PROFILES[arch].dmaQuiesceDetail,
      },
      {
        label: 'virtio_diskd.c · 64 位逻辑磁盘切片隔离',
        path: 'src/user/srv/virtio_diskd.c',
        highlightStart: 846,
        highlightEnd: 892,
        anchor: 'resolve_volume(',
        spanLines: 45,
        note: '依内核不可伪造 64b BLK_SLICE_BADGE 解码 (base, count) 硬裁剪扇区，彻底解耦 fs_param.h',
      },
      {
        label: 'blk_abi.h · 块设备切片 ABI',
        path: 'src/abi/blk_abi.h',
        highlightStart: 1,
        highlightEnd: 56,
        anchor: 'CAP_NAME_BLKD',
        spanLines: 56,
        note: '定义 64 位 BLK_SLICE_BADGE(base, count) 逻辑切片编码与零拷贝块读写协议',
      },
    ],
  },
  uartd: {
    id: 'uartd',
    displayName: 'uartd',
    tier: 130,
    tierLabel: 'Tier 130',
    canRecoverLabel: '回收 IRQ 后透明自愈',
    canRecoverTone: 'ok',
    ipcBoundary: 'uart_abi · CAP_N RX/TX ↑',
    gateTitle: '设备与中断门禁',
    gateText: () => '回收 UART0_IRQ & dev_map 映射',
    recoverySteps: ['回收 IRQ & dev_map', 'init 原位重启', '重授 DEV_ID_UART0', 'PING 恢复收发'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对 uartd 触发连杀熔断会关闭串口驱动端点，终端输入输出将停止，需点击 RESET 恢复。建议优先在 ext2d / fat32d 上体验单服务熔断隔离。',
    sources: () => [
      {
        label: 'uartd.c · RX/TX 中断驱动与 4 KiB 缓冲',
        path: 'src/user/srv/uartd.c',
        highlightStart: 92,
        highlightEnd: 126,
        anchor: 'service_uart_hw(',
        spanLines: 34,
        note: '通过逻辑 dev_map(DEV_ID_UART0, 0) 映射 16550A MMIO 并以 RX/TX 中断驱动向 consoled 异步通知',
      },
      {
        label: 'uart_abi.h · 串口 ABI',
        path: 'src/abi/uart_abi.h',
        highlightStart: 1,
        highlightEnd: 14,
        anchor: 'CAP_NAME_UARTD',
        spanLines: 14,
        note: '最小化 UART 非阻塞收发与低水位唤醒协议',
      },
    ],
  },
  timerd: {
    id: 'timerd',
    displayName: 'timerd',
    tier: 135,
    tierLabel: 'Tier 135 (叶子层)',
    canRecoverLabel: '0-tick 瞬时自愈',
    canRecoverTone: 'ok',
    ipcBoundary: 'timer_abi · 全层可调 (0..130 → 135)',
    gateTitle: '时钟控制门禁',
    gateText: () => '独占 SYSCALL_MASK_TIMER (SYS_timer_ctl)',
    recoverySteps: ['解绑 timer_ctl', '0-tick 即刻重启', '重授 TIMER 掩码', 'PING 重装截止期'],
    crashLoopSafe: true,
    sources: () => [
      {
        label: 'timerd.c · OOM 安全动态最小堆与 sbrk 回收',
        path: 'src/user/srv/timerd.c',
        highlightStart: 125,
        highlightEnd: 195,
        anchor: 'heap_push(',
        spanLines: 70,
        note: '32 槽静态保底 + 页对齐动态 sbrk 扩缩容最小堆，空闲时内存归零，将任意多路定时复用为单内核截止期',
      },
      {
        label: 'timer.c · 内核单目标 SYS_timer_ctl 原语',
        path: 'src/kernel/core/timer.c',
        highlightStart: 122,
        highlightEnd: 158,
        anchor: 'sys_timer_ctl(void)',
        spanLines: 36,
        note: '彻底移除内核 SYS_pause 全表睡眠扫描，仅由持有 SYSCALL_MASK_TIMER 的 timerd 设定单截止期通知',
      },
      {
        label: 'timer_abi.h · 用户态定时器协议',
        path: 'src/abi/timer_abi.h',
        highlightStart: 1,
        highlightEnd: 17,
        anchor: 'CAP_NAME_TIMERD',
        spanLines: 17,
        note: '定义 TIMER_OP_PING / TIMER_OP_SLEEP 与 TIMER_NOTIFY_TICK 到期通知位',
      },
    ],
  },
};

// ---- Shared Kernel & Shell Source Anchors ----

export const TOPO_SOURCE_LINK: SourceLink = {
  label: 'ipc.c · EIPC_TOPO 单向拓扑截断',
  path: 'src/kernel/ipc/ipc.c',
  highlightStart: 1069,
  highlightEnd: 1094,
  anchor: 'ipc_check_topo_locked(',
  spanLines: 25,
  note: 'caller_tier >= recv_tier 直接返回 EIPC_TOPO，从内核机制彻底消除服务间同步循环死锁',
};

export const SH_SOURCES: SourceLink[] = [
  {
    label: 'sh.c · 用户态 Shell 主循环',
    path: 'src/user/bin/sh.c',
    highlightStart: 294,
    highlightEnd: 326,
    anchor: 'main(void)',
    spanLines: 33,
    note: '普通用户进程仅持有 4 枚纯数据面 CAP_W（vfsd/procd/timerd/srvd），无任何硬件或控制面权限',
  },
  {
    label: 'init.c · proc_fork_cfg 原子洁净能力装配 sh',
    path: 'src/user/srv/init.c',
    highlightStart: 985,
    highlightEnd: 1024,
    anchor: 'try_spawn_shell(void)',
    spanLines: 40,
    note: '通过 proc_fork_cfg(FORK_CLEAN_CAPS, ...) 原子清空父控端点并精确注入 4 枚最小权限能力',
  },
];

export const KERNEL_SOURCES = (arch: Arch): SourceLink[] => [
  TOPO_SOURCE_LINK,
  {
    label: 'ipc.c · AsyncCall 与动态 kpool 原语',
    path: 'src/kernel/ipc/ipc.c',
    highlightStart: 2768,
    highlightEnd: 2816,
    anchor: 'sys_ipc_acall(void)',
    spanLines: 48,
    note: '提供 ipc_acall / ipc_areap 非阻塞请求与 IPC_MSG_ASYNC 直收快路径（more 计数），底层由动态页分块 kpool 支撑',
  },
  {
    label: `hal.c (${ARCH_PROFILES[arch].shortLabel}) · 硬件 DMA 静默`,
    path: ARCH_PROFILES[arch].halFile,
    highlightStart: ARCH_PROFILES[arch].halQuiesceLine,
    highlightEnd: ARCH_PROFILES[arch].halQuiesceLine + 24,
    anchor: 'hal_dev_quiesce_dma(',
    spanLines: 24,
    note: ARCH_PROFILES[arch].dmaQuiesceDetail,
  },
  {
    label: 'devmap.c · 逻辑 (dev_id, region) 设备映射与控制',
    path: 'src/kernel/dev/devmap.c',
    highlightStart: 128,
    highlightEnd: 176,
    anchor: 'sys_dev_map(void)',
    spanLines: 48,
    note: '取代原始物理地址映射：仅允许持有 SYSCALL_MASK_DEV + dev_mask 的驱动按逻辑 (dev_id, region) 映射 MMIO/RO ECAM',
  },
  {
    label: 'proc.c · 进程退出确定性资源回收序',
    path: 'src/kernel/core/proc.c',
    highlightStart: 1122,
    highlightEnd: 1168,
    anchor: 'kexit(int status)',
    spanLines: 46,
    note: 'kexit() 严格按 irq -> DMA 静默 -> devmap/pmem -> dead_queue 非阻塞退出门铃序回收全部资源',
  },
];

// ---- Dual-Arch Benchmark Baselines ----

export interface BenchmarkBaselineRow {
  id: 'boot' | 'xv6fs' | 'ext2' | 'fat32' | 'usertests';
  label: string;
  spec: string;
  volume?: 'xv6' | 'ext2' | 'fat32';
  rv64MonoSec: number;
  rv64MicroSec: number;
  rv64Speedup: string;
  rv64Ticks?: string;
  la64MonoSec: number;
  la64MicroSec: number;
  la64Speedup: string;
  la64Ticks?: string;
}

export const BENCHMARK_BASELINES: BenchmarkBaselineRow[] = [
  {
    id: 'boot',
    label: '冷启动到 Shell',
    spec: 'SMP 3 · 单根 init + 9 服务就绪',
    rv64MonoSec: 0.70,
    rv64MicroSec: 0.32,
    rv64Speedup: '2.2×',
    la64MonoSec: 0.51,
    la64MicroSec: 0.30,
    la64Speedup: '1.7×',
  },
  {
    id: 'xv6fs',
    label: 'xv6fs 顺序读写',
    spec: '3 × 128 KiB (WAL + 哈希 bcache + AsyncCall)',
    volume: 'xv6',
    rv64MonoSec: 15.09,
    rv64MicroSec: 5.27,
    rv64Speedup: '2.9×',
    rv64Ticks: '33t / 7t',
    la64MonoSec: 5.81,
    la64MicroSec: 2.97,
    la64Speedup: '2.0×',
    la64Ticks: '20t / 4t',
  },
  {
    id: 'ext2',
    label: 'ext2 顺序读写',
    spec: '3 × 256 KiB (16 KiB 批量 I/O + 异步流水线)',
    volume: 'ext2',
    rv64MonoSec: 21.92,
    rv64MicroSec: 6.65,
    rv64Speedup: '3.3×',
    rv64Ticks: '42t / 12t',
    la64MonoSec: 8.23,
    la64MicroSec: 3.77,
    la64Speedup: '2.2×',
    la64Ticks: '22t / 7t',
  },
  {
    id: 'fat32',
    label: 'FAT32 顺序读写',
    spec: '3 × 256 KiB (LFN + 独立哈希缓存)',
    volume: 'fat32',
    rv64MonoSec: 31.09,
    rv64MicroSec: 8.65,
    rv64Speedup: '3.6×',
    rv64Ticks: '52t / 13t',
    la64MonoSec: 11.83,
    la64MicroSec: 4.54,
    la64Speedup: '2.6×',
    la64Ticks: '28t / 7t',
  },
  {
    id: 'usertests',
    label: 'usertests -q 综合回归',
    spec: 'COW + 硬件 ASID + 本地核 IPC 直移交 (反超全对齐宏内核 1.32×/1.43×)',
    rv64MonoSec: 106.00,
    rv64MicroSec: 19.23,
    rv64Speedup: '5.5×',
    la64MonoSec: 66.26,
    la64MicroSec: 17.27,
    la64Speedup: '3.8×',
  },
];

// ---- In-Guest Invariant Verification Suites ----

export interface InvariantSpec {
  id: InvariantTestId;
  title: string;
  cmd: string;
  description: string;
  refDuration: string;
}

export const INVARIANT_TESTS: InvariantSpec[] = [
  {
    id: 'ipctest',
    title: 'ipctest',
    cmd: 'ipctest',
    description: '19 项能力授权、FROZEN 装配、动态 kpool、EIPC_TOPO、timerd 与 AsyncCall 回归',
    refDuration: '~9s',
  },
  {
    id: 'svcrecovertest',
    title: 'svcrecovertest',
    cmd: 'svcrecovertest',
    description: '全 8 可重启服务（含 timerd）崩溃自愈、多波次雪崩与挂载洁净态幂等回归',
    refDuration: '~39s',
  },
  {
    id: 'fscktest',
    title: 'fscktest',
    cmd: 'fscktest',
    description: 'ext2 / FAT32 脏位挂载自愈、已挂载拒绝与孤儿回收验证',
    refDuration: '~4-7s',
  },
  {
    id: 'dvmmap_pmem',
    title: 'dvmmaptest + pmemtest',
    cmd: 'dvmmaptest; pmemtest',
    description: '普通用户进程非法调用 dev_map / dev_ctl / devinfo / pmem_alloc 权限拒绝验证',
    refDuration: '~1s',
  },
];

// =========================================================================
// Static Least-Privilege Capability Contracts (verified against src/user/srv/init.c)
// =========================================================================

// IPC endpoint rights only (never overloaded for non-IPC kernel objects).
export type CapRight = 'CAP_R' | 'CAP_W' | 'CAP_N' | 'CAP_GRANT_R' | 'CAP_GRANT_W';

export interface CapGrantEntry {
  capName: string;
  targetEndpoint: string;
  rights: CapRight[];
  badgeRule: string;
  dynamicEpoch?: boolean;
  optional?: boolean;
  note: string;
}

export interface NodeCapabilityContract {
  nodeId: SelectableNodeId;
  tier: number | null;
  tierText: string;
  initFunction: string;
  initSource: (arch: Arch) => SourceLink;
  caps: CapGrantEntry[];
  hwGrants: {
    mmio: (arch: Arch) => string;
    irq: (arch: Arch) => string;
    dma: string;
    kernelHooks?: string;
  };
  denials: string[];
  generationNote: string;
}

const INIT_MANIFEST_SOURCE: SourceLink = {
  label: 'init.c · 声明式 svc_manifest 最小权限表',
  path: 'src/user/srv/init.c',
  highlightStart: 106,
  highlightEnd: 235,
  anchor: 'static const struct svc_manifest svcs[SVC_COUNT]',
  spanLines: 120,
  note: '全部 9 个常驻服务的 Tier、设备委托、依赖拓扑与具名能力清单均由单一声明式表驱动冷装配',
};

const INIT_SPAWN_SOURCE: SourceLink = {
  label: 'init.c · spawn_service_process() 冻结装配与特权委派',
  path: 'src/user/srv/init.c',
  highlightStart: 722,
  highlightEnd: 794,
  anchor: 'spawn_service_process(',
  spanLines: 72,
  note: '在 proc_create() 冻结窗内完成 ELF 装载、proc_set_tier、proc_set_priv 与 ipc_cap_grant，失败即 proc_abort 零泄漏回滚',
};

// Static least-privilege contracts for all 12 selectable topology nodes.
export const NODE_CAPABILITY_CONTRACTS: Record<SelectableNodeId, NodeCapabilityContract> = {
  init: {
    nodeId: 'init',
    tier: 0,
    tierText: 'Tier 0 (PROC_TIER_FREE · PID 1 监管根)',
    initFunction: 'bootstrap_core_services() · init.c',
    initSource: () => ({
      label: 'init.c · bootstrap_core_services() 9 服务引导与控制面端点',
      path: 'src/user/srv/init.c',
      highlightStart: 1098,
      highlightEnd: 1165,
      anchor: 'bootstrap_core_services(void)',
      spanLines: 68,
      note: 'init 内嵌 9 服务 CPIO 归档，持有纯控制面 CAP_GRANT_R|W 主控端点并绑定自身 dead_queue 退出门铃',
    }),
    caps: [
      {
        capName: 'svc_eps[0..8]',
        targetEndpoint: '9 个核心服务端点',
        rights: ['CAP_GRANT_R', 'CAP_GRANT_W'],
        badgeRule: '0（纯控制面保活，不持有 CAP_R）',
        note: '服务退出后 ep->receiver 立即清零使调用方快速得 EIPC_DEAD，同时保持端点驻留供原位重启',
      },
      {
        capName: 'init_recv_cap',
        targetEndpoint: 'init_master_ep (srvd / 退出门铃)',
        rights: ['CAP_R'],
        badgeRule: '0（接收 pm_bind 退出门铃、procd 通知与 SRV_BADGE_QUERY 只读查询）',
        note: '纯事件驱动单循环同时收割常驻服务退出、用户僵尸与响应 ps/findsrvpid 查询',
      },
      {
        capName: 'procd / vfsd / timerd',
        targetEndpoint: '3 枚基础设施客户端句柄',
        rights: ['CAP_W'],
        badgeRule: '0',
        note: '用于 init 自身 stdio、非阻塞 wait_nohang() 与异步退避定时器调度',
      },
    ],
    hwGrants: {
      mmio: () => '仅 devinfo() 查询 IRQ + proc_set_priv() 委托（自身不映射 MMIO）',
      irq: () => '仅通过 proc_set_priv().irq_mask 独占委托（自身不绑定中断）',
      dma: '自身不分配 pmem DMA 页',
      kernelHooks: '专属根权限：SYSCALL_MASK_ROOT · proc_create/set_tier/set_priv · pm_bind(自身 dead_queue)',
    },
    denials: [
      'kkill() 显式拒绝终止 PID 1（initproc 硬保护）',
      '通过 proc_fork_cfg(FORK_CLEAN_CAPS) 拉起 sh 时彻底剥离全部 9 枚主控端点',
      '自身不直接读写磁盘扇区或 UART 硬件寄存器',
    ],
    generationNote: 'PID 1 常驻不重启，与 procd 共同构成不可杀的用户态控制面 TCB。',
  },
  procd: {
    nodeId: 'procd',
    tier: 105,
    tierText: 'Tier 105 (SVC_TIER_PROC · 防杀用户态 TCB)',
    initFunction: 'svcs[SVC_PROC] + spawn_service_process() · init.c',
    initSource: () => INIT_MANIFEST_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_PROC]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '承接普通用户进程与 init 的 fork/exec/wait/kill/proclist 请求',
      },
      {
        capName: 'vfsd',
        targetEndpoint: 'svc_eps[SVC_VFS]',
        rights: ['CAP_W'],
        badgeRule: 'VFS_BADGE_PM (内核盖戳特权身份)',
        note: '以非阻塞 AsyncCall 下行协调 fork/exit FD 生命周期与流式 ELF64 装载',
      },
      {
        capName: 'init',
        targetEndpoint: 'init_master_ep',
        rights: ['CAP_N'],
        badgeRule: '0（非阻塞退出门铃）',
        note: '每当 ppid==1 用户子进程（如 sh）退出时向上投递 INIT_NOTIFY_CHILD_EXIT，杜绝轮询',
      },
    ],
    hwGrants: {
      mmio: () => '无（dev_mask = 0，dev_map/dev_ctl 拒绝）',
      irq: () => '无（irq_mask = 0，irq_bind 拒绝）',
      dma: '禁止（无 SYSCALL_MASK_PMEM）',
      kernelHooks: 'SYSCALL_MASK_TASK | SYSCALL_MASK_PM（proc_create/vm_alloc/resume/reap/kill 与 pm_bind）',
    },
    denials: [
      'kkill() 与 PM_OP_KILL 显式拒绝杀死 procd（与 PID 1 同属防杀 TCB）',
      '对 init 仅持 CAP_N 非阻塞门铃，禁止同步上呼（免 EIPC_TOPO 死锁）',
      '零常驻服务状态耦合（常驻服务退出直投 init 独立 dead_queue）',
    ],
    generationNote: '用户态控制面 TCB 常驻不重启，全量托管 POSIX 进程树与流式 ELF64 装载。',
  },
  vfsd: {
    nodeId: 'vfsd',
    tier: 110,
    tierText: 'Tier 110 (SVC_TIER_VFS)',
    initFunction: 'svcs[SVC_VFS] + spawn_service_process() · init.c',
    initSource: () => INIT_SPAWN_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_VFS]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '接收普通用户进程 vfs_abi 与 procd (VFS_BADGE_PM) 的文件/挂载/流装载请求',
      },
      {
        capName: 'consoled',
        targetEndpoint: 'svc_eps[SVC_CONSOLE]',
        rights: ['CAP_W'],
        badgeRule: '0（独立 1-RX + 1-TX AsyncCall 通道）',
        note: '严格自顶向下异步调用终端行规程，consoled 零反向能力',
      },
      {
        capName: 'xv6fsd',
        targetEndpoint: 'svc_eps[SVC_XV6FS]',
        rights: ['CAP_W'],
        badgeRule: 'vfs_client_epoch (单调递增)',
        dynamicEpoch: true,
        note: '硬依赖：挂载根卷 / 并以单调 Epoch Badge 隔离旧会话',
      },
      {
        capName: 'ext2d',
        targetEndpoint: 'svc_eps[SVC_EXT2]',
        rights: ['CAP_W'],
        badgeRule: 'vfs_client_epoch (单调递增)',
        dynamicEpoch: true,
        optional: true,
        note: '可选卷能力：若 ext2d 已熔断则重启时不注入（隔离失效卷）',
      },
      {
        capName: 'fat32d',
        targetEndpoint: 'svc_eps[SVC_FAT32]',
        rights: ['CAP_W'],
        badgeRule: 'vfs_client_epoch (单调递增)',
        dynamicEpoch: true,
        optional: true,
        note: '可选卷能力：若 fat32d 已熔断则重启时不注入（隔离失效卷）',
      },
    ],
    hwGrants: {
      mmio: () => '无（dev_mask = 0，dev_map 拒绝）',
      irq: () => '无（irq_mask = 0，irq_bind 拒绝）',
      dma: '禁止（pmem_alloc 拒绝）',
      kernelHooks: '零特权系统调用（仅 SYSCALL_MASK_BASE；内核已彻底清除 exec_bind / proc_hook）',
    },
    denials: [
      '零 procd 能力，无法篡改进程表或向上回呼 Tier 105',
      '无 virtio_diskd (CAP_NAME_BLKD) 与 uartd 能力，严禁绕过下层直访硬件',
      '强制 ETXTBSY 互斥：正在流式 exec 装载的可执行文件禁止打开写入',
    ],
    generationNote: '每次重启由 init 递增 vfs_client_epoch（按本会话重启次数推算与当前 Gen 一致），旧会话 FD 主动失效。',
  },
  xv6fsd: {
    nodeId: 'xv6fsd',
    tier: 120,
    tierText: 'Tier 120 (SVC_TIER_FS)',
    initFunction: 'svcs[SVC_XV6FS] · BLK_SLICE_BADGE(0, FSSIZE) · init.c',
    initSource: () => INIT_MANIFEST_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_XV6FS]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '仅接收来自 vfsd 的 fs_abi 请求并校验单调 client_badge',
      },
      {
        capName: 'virtio_diskd',
        targetEndpoint: 'svc_eps[SVC_BLK]',
        rights: ['CAP_W'],
        badgeRule: 'BLK_SLICE_BADGE(0, FSSIZE)',
        note: '64 位不可伪造逻辑磁盘切片 Badge，将扇区读写硬裁剪至根卷区间',
      },
    ],
    hwGrants: {
      mmio: () => '无（dev_mask = 0）',
      irq: () => '无（irq_mask = 0）',
      dma: '禁止（无硬件 DMA 权限）',
    },
    denials: [
      '无 CAP_NAME_VFSD、procd 与终端能力，不可直连用户进程或控制台',
      '无法篡改 64 位切片 Badge 越区读写 ext2 / FAT32 分区',
      'EIPC_TOPO 禁止横向调用 ext2d/fat32d/consoled 或向上回呼 vfsd',
    ],
    generationNote: '原位重启后由 init 从内置 CPIO 拉起，重放 WAL 并经 vfsd 统一事务路径异步原位重挂 /。',
  },
  ext2d: {
    nodeId: 'ext2d',
    tier: 120,
    tierText: 'Tier 120 (SVC_TIER_FS)',
    initFunction: 'svcs[SVC_EXT2] · BLK_SLICE_BADGE(FSSIZE, EXT2SIZE) · init.c',
    initSource: () => INIT_MANIFEST_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_EXT2]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '仅处理 /mnt ext2 卷的 fs_abi 操作与独立 128 块 bcache',
      },
      {
        capName: 'virtio_diskd',
        targetEndpoint: 'svc_eps[SVC_BLK]',
        rights: ['CAP_W'],
        badgeRule: 'BLK_SLICE_BADGE(FSSIZE, EXT2SIZE)',
        note: '64 位不可伪造逻辑切片 Badge，仅允许访问 ext2 磁盘区间',
      },
    ],
    hwGrants: {
      mmio: () => '无（dev_mask = 0）',
      irq: () => '无（irq_mask = 0）',
      dma: '禁止（无硬件 DMA 权限）',
    },
    denials: [
      '无法访问根卷 xv6fs 或 FAT32 磁盘切片（Badge 单调性防篡改）',
      '无任何 MMIO / IRQ / DMA 或控制台输出权限',
      '5 秒内连崩 >5 次触发单服务熔断时，/ 与 /fat 零影响',
    ],
    generationNote: '原位重启后推进挂载代次，由 vfsd 异步事务重挂 /mnt 并按 s_state 脏位触发 fsck 自愈。',
  },
  fat32d: {
    nodeId: 'fat32d',
    tier: 120,
    tierText: 'Tier 120 (SVC_TIER_FS)',
    initFunction: 'svcs[SVC_FAT32] · BLK_SLICE_BADGE(FAT32START, 0) · init.c',
    initSource: () => INIT_MANIFEST_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_FAT32]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '独立地址空间处理 /fat FAT32/LFN 与私有 128 块 bcache',
      },
      {
        capName: 'virtio_diskd',
        targetEndpoint: 'svc_eps[SVC_BLK]',
        rights: ['CAP_W'],
        badgeRule: 'BLK_SLICE_BADGE(FAT32START, 0)',
        note: '64 位不可伪造逻辑切片 Badge，严格限定 FAT32 尾部切片区间',
      },
    ],
    hwGrants: {
      mmio: () => '无（dev_mask = 0）',
      irq: () => '无（irq_mask = 0）',
      dma: '禁止（无硬件 DMA 权限）',
    },
    denials: [
      '无法访问根卷 xv6fs 或 ext2 磁盘切片',
      '无任何 MMIO / IRQ / DMA 或控制台输出权限',
      '单服务熔断隔离后，/ 与 /mnt 持续正常工作',
    ],
    generationNote: '原位重启后由 vfsd 异步事务重挂 /fat 并依 FAT[1] 脏位自动执行 fat32_fsck。',
  },
  consoled: {
    nodeId: 'consoled',
    tier: 120,
    tierText: 'Tier 120 (SVC_TIER_CONSOLE)',
    initFunction: 'svcs[SVC_CONSOLE] · 零硬件零反链 · init.c',
    initSource: () => INIT_MANIFEST_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_CONSOLE]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '接收 vfsd 1-RX/1-TX AsyncCall 请求及 uartd 的 CAP_N 收发就绪通知',
      },
      {
        capName: 'uartd',
        targetEndpoint: 'svc_eps[SVC_UART]',
        rights: ['CAP_W'],
        badgeRule: '0',
        note: '合法下行调用 Tier 130 串口驱动执行原始字节流收发',
      },
    ],
    hwGrants: {
      mmio: () => '无（零硬件特权）',
      irq: () => '无（零中断特权）',
      dma: '禁止（零 DMA 权限）',
    },
    denials: [
      '对 vfsd 零反向能力持有（严格自顶向下能力 DAG，杜绝任何上行通路）',
      '无块设备与任何文件系统后端能力',
      '完全隔离 16550A 硬件寄存器细节；uartd 崩溃重启用不误杀挂起 read(0)',
    ],
    generationNote: '原位重启经 CONSOLE_OP_PING 异步探活上线，自动恢复规范行规程与分层生命周期通知。',
  },
  virtio_diskd: {
    nodeId: 'virtio_diskd',
    tier: 130,
    tierText: 'Tier 130 (SVC_TIER_DRV · 纯叶子块驱动)',
    initFunction: 'svcs[SVC_BLK] + proc_set_priv(DEV_ID_BLK0) · init.c',
    initSource: () => INIT_SPAWN_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_BLK]',
        rights: ['CAP_R'],
        badgeRule: '0（入站解码调用方 64b BLK_SLICE_BADGE）',
        note: '唯一入站能力，按 64 位逻辑切片 Badge 硬裁剪扇区，零文件系统布局认知',
      },
    ],
    hwGrants: {
      mmio: (arch) => `DEV_ID_BLK0 · dev_map(dev, region) + dev_ctl (${ARCH_PROFILES[arch].blkBus})`,
      irq: (arch) => `blk_irq · proc_priv.irq_mask (${ARCH_PROFILES[arch].irqCtrl})`,
      dma: 'SYSCALL_MASK_PMEM · 固定物理 DMA 页（退出前 HAL 静默回读确认后立即回收）',
    },
    denials: [
      '0 出站 IPC 能力（无法主动发起任何跨服务同步调用或异步通知）',
      '无 DEV_ID_UART0 授权，无法映射串口寄存器或劫持 UART0_IRQ',
      '零物理地址直映：仅能通过逻辑 (dev_id, region) 映射已分配 BAR / 只读 ECAM 页',
    ],
    generationNote: '退出时 kexit() 先确认硬件 DMA 停机再回收 IRQ/dev_map/pmem，init 重授特权并经异步 PING 探活上线。',
  },
  uartd: {
    nodeId: 'uartd',
    tier: 130,
    tierText: 'Tier 130 (SVC_TIER_DRV · 串口叶子驱动)',
    initFunction: 'svcs[SVC_UART] + proc_set_priv(DEV_ID_UART0) · init.c',
    initSource: () => INIT_SPAWN_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_UART]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '接收 consoled 的非阻塞 UART_OP_WRITE / UART_OP_READ_POLL 请求',
      },
      {
        capName: 'consoled',
        targetEndpoint: 'svc_eps[SVC_CONSOLE]',
        rights: ['CAP_N'],
        badgeRule: '0（非阻塞异步通知）',
        note: '中断到达后通过纯数据面 CAP_N 异步唤醒 consoled，严禁同步上呼',
      },
    ],
    hwGrants: {
      mmio: () => 'DEV_ID_UART0 · dev_map(DEV_ID_UART0, 0) (16550A MMIO)',
      irq: (arch) => `uart_irq · proc_priv.irq_mask (${ARCH_PROFILES[arch].irqCtrl})`,
      dma: '无（无 SYSCALL_MASK_PMEM，串口为 PIO 中断驱动）',
    },
    denials: [
      '无任何 CAP_W 出站同步调用能力，杜绝驱动层反向阻塞上层',
      '无 DEV_ID_BLK0 授权，无法访问 VirtIO 块设备或磁盘数据',
      '崩溃后内核自动回收 UART0_IRQ & dev_map 映射再交由新代次实例接管',
    ],
    generationNote: '重启时内核先解绑旧实例中断与 MMIO，init 重新委托 DEV_ID_UART0 并异步 PING 验活。',
  },
  timerd: {
    nodeId: 'timerd',
    tier: 135,
    tierText: 'Tier 135 (SVC_TIER_TIMER · 纯叶子定时器)',
    initFunction: 'svcs[SVC_TIMER] + SYSCALL_MASK_TIMER · init.c',
    initSource: () => INIT_SPAWN_SOURCE,
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_TIMER]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '承接 init、sh 及所有 0..130 层服务的 TIMER_OP_SLEEP 定时请求',
      },
    ],
    hwGrants: {
      mmio: () => '无（dev_mask = 0）',
      irq: () => '无硬件外设 IRQ（通过 SYS_timer_ctl 绑定单时钟截止期通知位）',
      dma: '禁止（无硬件 DMA 权限）',
      kernelHooks: '独占 SYSCALL_MASK_TIMER（SYS_timer_ctl 单目标截止期设定）',
    },
    denials: [
      '0 出站 IPC 能力（纯叶子节点 Tier 135，所有上层皆可安全调用且永不成环）',
      '无任何文件系统、块设备或串口 MMIO/IRQ 权限',
      '闲置时通过 sbrk 退回动态堆页至 32 槽静态保底，零常驻堆碎片',
    ],
    generationNote: '采用 0-tick 瞬时自愈策略，崩溃后唤醒所有在途睡眠者并在恢复后自动重装监管截止期。',
  },
  sh: {
    nodeId: 'sh',
    tier: 0,
    tierText: 'Tier 0 (PROC_TIER_FREE · 普通用户进程)',
    initFunction: 'try_spawn_shell() · proc_fork_cfg(FORK_CLEAN_CAPS) · init.c',
    initSource: () => ({
      label: 'init.c · try_spawn_shell() 原子洁净能力注入',
      path: 'src/user/srv/init.c',
      highlightStart: 985,
      highlightEnd: 1024,
      anchor: 'try_spawn_shell(void)',
      spanLines: 40,
      note: '通过 proc_fork_cfg(FORK_CLEAN_CAPS, ...) 剥离 init 全部主控端点并仅注入 4 枚最小数据面能力',
    }),
    caps: [
      {
        capName: 'vfsd (CAP_NAME_VFSD)',
        targetEndpoint: 'svc_eps[SVC_VFS]',
        rights: ['CAP_W'],
        badgeRule: '0',
        note: '所有 POSIX 文件/目录/管道/终端/挂载调用均直连 vfsd',
      },
      {
        capName: 'procd (CAP_NAME_PROCD)',
        targetEndpoint: 'svc_eps[SVC_PROC]',
        rights: ['CAP_W'],
        badgeRule: '0',
        note: '所有 fork/exec/wait/kill/proclist 进程管理均直连 procd',
      },
      {
        capName: 'timerd (CAP_NAME_TIMERD)',
        targetEndpoint: 'svc_eps[SVC_TIMER]',
        rights: ['CAP_W'],
        badgeRule: '0',
        note: '用户态 pause() / 延时睡眠直连叶子定时器服务 timerd',
      },
      {
        capName: 'srvd (CAP_NAME_SRVD)',
        targetEndpoint: 'init_master_ep (只读服务目录)',
        rights: ['CAP_W'],
        badgeRule: 'SRV_BADGE_QUERY (1<<61 · 只读门控)',
        note: '供 ps / findsrvpid 查询常驻服务权威目录，严禁越权触碰监管控制面',
      },
    ],
    hwGrants: {
      mmio: () => '禁止（dev_map / dev_ctl / devinfo 全部拒绝）',
      irq: () => '禁止（默认拒绝硬件 IRQ 绑定与委托）',
      dma: '禁止（pmem_alloc 全部拒绝）',
    },
    denials: [
      '无任何 init 主控端点（CAP_GRANT_* 已被 FORK_CLEAN_CAPS 彻底剥离）',
      '无法直接调用 xv6fsd / ext2d / fat32d / virtio_diskd / consoled / uartd',
      '无 SYSCALL_MASK_ROOT/TASK/PM/DEV/IRQ/TIMER，proc_fork_cfg 严禁申请 Tier 100..255',
    ],
    generationNote: '非守护进程不受 5 秒熔断约束；被强杀或 vfsd 重建后由 init 收到 procd 退出门铃自动拉起新会话。',
  },
  kernel: {
    nodeId: 'kernel',
    tier: null,
    tierText: 'S-Mode / PLV0 纯机制微内核 TCB',
    initFunction: '纯机制仲裁层 · ipc.c / kpool.c / devmap.c / timer.c / proc.c',
    initSource: () => TOPO_SOURCE_LINK,
    caps: [
      {
        capName: 'ipc_cap + kpool',
        targetEndpoint: '动态页分块端点/异步槽池 · 每进程 NOIPC=16',
        rights: ['CAP_R', 'CAP_W', 'CAP_N', 'CAP_GRANT_R', 'CAP_GRANT_W'],
        badgeRule: '内核强制盖戳 64b badge & sender_pid（不可伪造）',
        note: '能力严格限于 IPC 端点通信权；非 IPC 权限统一归口 struct proc_priv 掩码表',
      },
    ],
    hwGrants: {
      mmio: (arch) => `devmap.c 逻辑 (dev_id, region) 映射 + dev_ctl · ${ARCH_PROFILES[arch].blkBus}`,
      irq: (arch) => `irq.c 默认拒绝路由 + proc_priv.irq_mask · ${ARCH_PROFILES[arch].irqCtrl}`,
      dma: 'pmem.c 独立固定物理页 + HAL 硬件 DMA 静默回读门禁（失败永久熔断故障设备）',
      kernelHooks: '零 FS / 驱动 / 进程管理 / CPIO / 逆向 ipc_kcall（9/9 ELF 符号门禁实检）',
    },
    denials: [
      'EIPC_TOPO 内核强制截断同层/逆向同步 IPC，消除死锁',
      '单 CAP_R 唯一性、CLOFORK 与 FROZEN 预启动原子装配',
      'kexit() 确定性顺序清理 IRQ → DMA 静默 → devmap/pmem → dead_queue 非阻塞退出门铃',
    ],
    generationNote: '内核作为最小可信计算基（TCB）全程常驻，连 initramfs CPIO 与 exec.c 也已迁出至用户态。',
  },
};

// =========================================================================
// View 04: Live User-Space IPC Mechanism Lab Metadata (ipcdemo)
// =========================================================================

export interface IpcLabCaseMeta {
  id: IpcLabCaseId;
  index: string;
  title: string;
  category: 'attack' | 'compare';
  categoryLabel: string;
  tagline: string;
  summary: string;
  syscalls: string[];
  sources: SourceLink[];
}

export const IPC_LAB_ORDER: IpcLabCaseId[] = ['badge', 'topo', 'grant', 'async', 'bench'];

// Five live /ipcdemo mechanism demos (attack/defense and async/pipe comparisons).
export const IPC_LAB_CATALOG: Record<IpcLabCaseId, IpcLabCaseMeta> = {
  badge: {
    id: 'badge',
    index: '01',
    title: '能力权限与防伪造 Badge',
    category: 'attack',
    categoryLabel: '攻防验真',
    tagline: '单 CAP_R · FROZEN/CLOFORK · Badge 单调性与内核盖戳',
    summary:
      '实机验证纯控制面工厂句柄不可直收发、第二枚 CAP_R 遭 EIPC_BUSY 拒绝、scoped CAP_GRANT_W 禁止篡改/清零 Badge、fork 自动剥离管理能力，以及客户端伪造 req.badge=0xDEADBEEF 被内核强制覆写为 0xCAFE1234。',
    syscalls: ['ipc_ep_create', 'ipc_cap_mint', 'proc_fork_cfg', 'ipc_call', 'ipc_recv'],
    sources: [
      {
        label: 'ipc.c · sys_ipc_cap_mint 权限与 Badge 单调性',
        path: 'src/kernel/ipc/ipc.c',
        highlightStart: 2082,
        highlightEnd: 2146,
        anchor: 'sys_ipc_cap_mint(void)',
        spanLines: 64,
        note: '强制校验单 CAP_R 唯一性及非零 scoped badge 不可篡改/清零',
      },
      {
        label: 'ipcdemo.c · demo_badge 实机攻防用例',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 195,
        highlightEnd: 345,
        anchor: 'demo_badge(void)',
        spanLines: 150,
        note: '基于 procd FROZEN 原子装配与现有 syscall 实机验证 6 项能力边界',
      },
    ],
  },
  topo: {
    id: 'topo',
    index: '02',
    title: 'EIPC_TOPO 分层死锁截断',
    category: 'attack',
    categoryLabel: '攻防验真',
    tagline: '单调升层 20→30 · 降层/逆向/同层截断 · CAP_N 上行合法',
    summary:
      '通过 procd 的 proc_fork_cfg 原子冻结装配与 proclist 构建 Client(0)→Mid(20)→Leaf(30) 真实子进程 DAG，实测服务层 Tier 100 越权被拒、syscall_mask 拦停运行期改层、单调降层遭拒，验证合法下行放行、逆向/同层/自呼即时返回 EIPC_TOPO (-7) 与 CAP_N 合法上行。',
    syscalls: ['proc_fork_cfg', 'proclist', 'ipc_call', 'ipc_notify'],
    sources: [
      TOPO_SOURCE_LINK,
      {
        label: 'ipcdemo.c · demo_topo 实机 DAG 与单调升层攻防',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 353,
        highlightEnd: 618,
        anchor: 'demo_topo(void)',
        spanLines: 160,
        note: '使用用户子层 1..99 复现多级子 DAG 单调升层、EIPC_TOPO 截断与 CAP_N 上报',
      },
    ],
  },
  grant: {
    id: 'grant',
    index: '03',
    title: '零拷贝临时内存授权边界',
    category: 'attack',
    categoryLabel: '攻防验真',
    tagline: '隐藏调用方 VA · 只读防写 · 越界防读 · 回复即自动撤销',
    summary:
      '通过 ipc_call_grant 授予 64B 只读窗与 64B 只写窗（服务端完全看不到客户端 VA），实机攻击“写只读窗”、“128B 越界读”、“读只写窗”及“回复后重用 rcvid 读”，逐项命中 EIPC_PERM / EIPC_INVAL / EIPC_DEAD 且原内存零篡改。',
    syscalls: ['ipc_call_grant', 'ipc_grant_read', 'ipc_grant_write', 'ipc_reply'],
    sources: [
      {
        label: 'ipc.c · sys_ipc_grant_copy 跨空间边界校验',
        path: 'src/kernel/ipc/ipc.c',
        highlightStart: 2425,
        highlightEnd: 2497,
        anchor: 'sys_ipc_grant_copy(void)',
        spanLines: 72,
        note: '校验 rcvid 代次、方向权限位（R/W）与偏移长度溢出后跨页表直接拷贝',
      },
      {
        label: 'ipcdemo.c · demo_grant 实机攻防用例',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 625,
        highlightEnd: 766,
        anchor: 'demo_grant(void)',
        spanLines: 140,
        note: '验证 6 项调用期零拷贝内存授权边界与回复后自动失效',
      },
    ],
  },
  async: {
    id: 'async',
    index: '04',
    title: 'AsyncCall 并发管线 vs 同步串行',
    category: 'compare',
    categoryLabel: '机制对比',
    tagline: '6 笔并发提交 · IPC_MSG_ASYNC 直收+批量收割 · 崩溃 1:1 EIPC_DEAD',
    summary:
      '同一模拟慢 I/O 服务（经 timerd 延时 1 tick）处理 6 笔请求：同步 ipc_call 逐笔阻塞约 6 ticks，而 ipc_acall 经动态 kpool 一次性非阻塞压入全部 6 笔并由 IPC_MSG_ASYNC（直载首笔 + more 余量提示按需 ipc_areap）逆序收割，同时验证服务中途崩溃时 3/3 确定性收割 EIPC_DEAD。',
    syscalls: ['ipc_call_grant', 'ipc_acall', 'ipc_areap', 'ipc_recv'],
    sources: [
      {
        label: 'ipc.c · sys_ipc_acall 非阻塞提交与动态 kpool',
        path: 'src/kernel/ipc/ipc.c',
        highlightStart: 2768,
        highlightEnd: 2824,
        anchor: 'sys_ipc_acall(void)',
        spanLines: 56,
        note: '动态页分块 kpool 支撑的异步请求槽池，配合 96B ipc_msg 的 IPC_MSG_ASYNC 直收快路径与 more 批量收割实现零队头阻塞',
      },
      {
        label: 'ipcdemo.c · demo_async 同步/异步实测对比',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 774,
        highlightEnd: 989,
        anchor: 'demo_async(void)',
        spanLines: 165,
        note: '实机对比 6 笔串行 ipc_call 与 6 笔并发 ipc_acall 及服务崩溃 1:1 收割',
      },
    ],
  },
  bench: {
    id: 'bench',
    index: '05',
    title: '内核直连 IPC vs 用户态 POSIX Pipe',
    category: 'compare',
    categoryLabel: '性能对比',
    tagline: '2000 轮实机往返 (88B/40B) · 直观量化微内核传输开销',
    summary:
      '在当前实机 QEMU 连续执行 2000 轮 88B/40B 双向往返，对比直接走内核 ipc_call + ipc_reply_recv 直移交与经由 vfsd 转发的 POSIX pipe(write/read)，实测揭示纯机制 IPC 传输层本身的极低路径成本。',
    syscalls: ['ipc_call', 'ipc_reply_recv', 'pipe', 'read', 'write'],
    sources: [
      {
        label: 'ipcdemo.c · demo_bench 2000 轮往返对比',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 996,
        highlightEnd: 1142,
        anchor: 'demo_bench(void)',
        spanLines: 146,
        note: '预热后连续 2000 轮直连 IPC 与 VFS Pipe 实机计时',
      },
      {
        label: 'ipc.c · sys_ipc_call_grant / 同步快速直移交',
        path: 'src/kernel/ipc/ipc.c',
        highlightStart: 2287,
        highlightEnd: 2335,
        anchor: 'sys_ipc_call_grant(void)',
        spanLines: 48,
        note: '微内核同步调用热路径零堆分配快速直移交',
      },
    ],
  },
};
