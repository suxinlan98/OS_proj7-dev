// SPDX-License-Identifier: BSD-2-Clause
// Hardware platform metadata, service diagnostics, curated src/ source map,
// and dual-architecture benchmark baseline data (synced with docs/benchmark.md).

import type {
  Arch,
  InvariantTestId,
  IpcLabCaseId,
  SelectableNodeId,
  ServiceId,
} from './protocol.js';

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
    virtioSubtitle: '无缓存 VirtIO-MMIO v2 块驱动 · 依内核盖戳 Badge 强隔离三分区 · 固定 DMA 页',
    kernelBanner: '纯机制微内核 TCB · RISC-V Sv39 & LoongArch64 4级页表 双架构 HAL',
    halFile: 'src/kernel/arch/riscv/hal.c',
    halQuiesceLine: 137,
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
    dmaQuiesceDetail: '清除 ECAM PCI_COMMAND_MASTER 位并经 io_fence() 回读确认停机',
    virtioSubtitle: '无缓存 VirtIO-PCI Modern 块驱动 · 依内核盖戳 Badge 强隔离三分区 · 固定 DMA 页',
    kernelBanner: '纯机制微内核 TCB · LoongArch64 4级页表 & RISC-V Sv39 双架构 HAL',
    halFile: 'src/kernel/arch/loongarch/hal.c',
    halQuiesceLine: 225,
  },
};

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
    displayName: '/boot/init',
    tier: 0,
    tierLabel: 'Tier 0 (PID 1)',
    canRecoverLabel: '内核防杀保护（拒绝终止）',
    canRecoverTone: 'protected',
    ipcBoundary: '纯控制面 CAP_GRANT_R|W',
    gateTitle: '内核进程保护',
    gateText: () => 'kkill() 显式拒绝 p == initproc',
    recoverySteps: ['收到 kill 1', 'kkill() 判据拦截', '返回 -1 保持原 PID 1'],
    crashLoopSafe: false,
    crashLoopWarning: 'PID 1 受内核 kkill() 硬保护，无法被杀死或触发崩溃熔断。',
    sources: () => [
      {
        label: 'init.c · 监管与熔断主循环',
        path: 'src/user/srv/init.c',
        highlightStart: 627,
        highlightEnd: 709,
        anchor: 'recover_one_service(',
        spanLines: 82,
        note: 'recover_one_service() 先校验依赖就绪、再按 5 秒窗 5 次阈值熔断并向 vfsd 重播恢复通知',
      },
      {
        label: 'proc.c · PID 1 防杀边界',
        path: 'src/kernel/core/proc.c',
        highlightStart: 1116,
        highlightEnd: 1142,
        anchor: 'kkill(int pid)',
        spanLines: 28,
        note: 'kkill() 显式拒绝终止 initproc，防止系统失去监管根进程',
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
    ipcBoundary: 'vfs_abi · 单调 Epoch Badge',
    gateTitle: '内核解绑与孤儿回收',
    gateText: () => '解绑 exec_bind / proc_hook',
    recoverySteps: ['EIPC_DEAD', '旧 sh 退出', '递增 Badge 重启', '回收孤儿块', '拉起新 sh'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对 vfsd 触发连杀熔断将关闭统一 VFS 端点并中断当前 Shell 会话，需点击右侧 RESET 冷重启恢复。建议优先在 ext2d / fat32d 上体验单服务熔断隔离。',
    sources: () => [
      {
        label: 'vfsd.c · 主循环与挂接',
        path: 'src/user/srv/vfsd.c',
        highlightStart: 716,
        highlightEnd: 775,
        anchor: 'main(void)',
        spanLines: 60,
        note: 'vfsd 启动挂接 root、注册 proc_hook/exec_bind，并以非阻塞事件循环调度 AsyncCall 与服务重启通知',
      },
      {
        label: 'vfs_async.c · AsyncCall 非阻塞调度',
        path: 'src/user/srv/vfs_async.c',
        highlightStart: 190,
        highlightEnd: 248,
        anchor: 'async_acall_simple(',
        spanLines: 58,
        note: '通过单线程 AsyncCall (ipc_acall/ipc_areap) 解耦后端读写、挂载与 fsck，避免慢 I/O 阻塞主循环',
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
        label: 'init.c · 表驱动服务装配与代次递增',
        path: 'src/user/srv/init.c',
        highlightStart: 396,
        highlightEnd: 468,
        anchor: 'launch_service(',
        spanLines: 72,
        note: 'init 按声明式 svc_manifest 表重启 vfsd 时递增 vfs_client_epoch，并将 ext2d/fat32d 标为 CAP_TMPL_OPT 可选能力',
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
    ipcBoundary: 'fs_abi · Badge: XV6',
    gateTitle: '根卷一致性门禁',
    gateText: () => 'WAL 重放 + 孤儿 inode 回收',
    recoverySteps: ['ROOT_DOWN', 'initramfs 原位重启', 'vfsd 原位重挂 /', 'WAL 重放', '子挂载存活'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对根卷服务 xv6fsd 触发熔断将导致根文件系统不可用，需点击 RESET 恢复。建议优先在 ext2d / fat32d 上体验单卷熔断隔离。',
    sources: () => [
      {
        label: 'xv6fsd.c · 根卷后端入口',
        path: 'src/user/srv/xv6fsd.c',
        highlightStart: 1425,
        highlightEnd: 1454,
        anchor: 'static const struct fs_ops xv6_ops',
        spanLines: 30,
        note: '只通过带 BLK_VOL_XV6 Badge 的 CAP_W 向下调用 virtio_diskd，支持异步块管线与私有 bcache',
      },
      {
        label: 'xv6fs_log.c · WAL 崩溃恢复',
        path: 'src/user/srv/xv6fs_log.c',
        highlightStart: 172,
        highlightEnd: 221,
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
    ipcBoundary: 'fs_abi · Badge: EXT2',
    gateTitle: '磁盘一致性门禁',
    gateText: () => 's_state 脏位触发 ext2_fsck',
    recoverySteps: ['CAP_R 关闭隔离', 'init 原位重启', '自动重挂 /mnt', 's_state fsck 自愈'],
    crashLoopSafe: true,
    sources: () => [
      {
        label: 'ext2d.c · ext2 后端入口',
        path: 'src/user/srv/ext2d.c',
        highlightStart: 2705,
        highlightEnd: 2735,
        anchor: 'static const struct fs_ops ext2_ops',
        spanLines: 31,
        note: '独立地址空间与 128 块私有 LRU bcache，通过 BLK_VOL_EXT2 分区隔离',
      },
      {
        label: 'vfs_mount.c · 自动重挂恢复',
        path: 'src/user/srv/vfs_mount.c',
        highlightStart: 490,
        highlightEnd: 560,
        anchor: 'vfs_recover_mount(',
        spanLines: 70,
        note: 'vfs_recover_mount() 收到 EXT2_RESTART 通知后原位重建挂载代次与目录骨架',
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
    ipcBoundary: 'fs_abi · Badge: FAT32',
    gateTitle: '磁盘一致性门禁',
    gateText: () => 'FAT[1] 脏位触发 fat32_fsck',
    recoverySteps: ['CAP_R 关闭隔离', 'init 原位重启', '自动重挂 /fat', 'FAT[1] fsck 自愈'],
    crashLoopSafe: true,
    sources: () => [
      {
        label: 'fat32d.c · FAT32/LFN 后端入口',
        path: 'src/user/srv/fat32d.c',
        highlightStart: 2694,
        highlightEnd: 2724,
        anchor: 'static const struct fs_ops fat32_ops',
        spanLines: 31,
        note: '支持 LFN 长文件名与独立 128 块 bcache，通过 BLK_VOL_FAT32 严格分区隔离',
      },
      {
        label: 'vfs_mount.c · 自动重挂恢复',
        path: 'src/user/srv/vfs_mount.c',
        highlightStart: 490,
        highlightEnd: 560,
        anchor: 'vfs_recover_mount(',
        spanLines: 70,
        note: '非根卷后端重启后的透明重挂与失败回滚保护',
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
    ipcBoundary: 'console_abi · CAP_N ↑',
    gateTitle: '最小权限边界',
    gateText: () => '零 MMIO / 零 IRQ / 零 DMA',
    recoverySteps: ['CAP_R 关闭', 'init 原位重启', 'PING 门控就绪', '规范行规程恢复'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对 consoled 触发连杀熔断会永久关闭终端输入行规程端点，当前交互需点击 RESET 恢复。建议优先在 ext2d / fat32d 上体验单服务熔断隔离。',
    sources: () => [
      {
        label: 'consoled.c · 行规程与非阻塞 TX/RX',
        path: 'src/user/srv/consoled.c',
        highlightStart: 77,
        highlightEnd: 150,
        anchor: 'process_rx_char(',
        spanLines: 72,
        note: '处理 Ctrl-P / Ctrl-D / 退格回显，并通过非阻塞 CAP_N 异步通知 vfsd 输入就绪与 TX 水位唤醒',
      },
      {
        label: 'console_abi.h · 终端协议',
        path: 'src/abi/console_abi.h',
        highlightStart: 1,
        highlightEnd: 20,
        anchor: 'CAP_NAME_CONSOLED',
        spanLines: 20,
        note: 'consoled 与 vfsd 间的无硬件依赖定宽协议',
      },
    ],
  },
  virtio_diskd: {
    id: 'virtio_diskd',
    displayName: 'virtio_diskd',
    tier: 130,
    tierLabel: 'Tier 130',
    canRecoverLabel: '可原位透明自愈',
    canRecoverTone: 'ok',
    ipcBoundary: 'blk_abi · 3 卷 Badge',
    gateTitle: '硬件 DMA 门禁',
    gateText: (arch) => ARCH_PROFILES[arch].dmaQuiesceShort,
    recoverySteps: ['EIPC_DEAD', 'DMA 静默', '回收 IRQ & pmem', 'PING 上线'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对块设备驱动 virtio_diskd 触发熔断将使所有磁盘卷不可访问，需点击 RESET 恢复。建议优先在 ext2d / fat32d 上体验单服务熔断隔离。',
    sources: (arch) => [
      {
        label: `hal.c (${ARCH_PROFILES[arch].shortLabel}) · 硬件 DMA 静默回读`,
        path: ARCH_PROFILES[arch].halFile,
        highlightStart: ARCH_PROFILES[arch].halQuiesceLine,
        highlightEnd: ARCH_PROFILES[arch].halQuiesceLine + 20,
        anchor: 'hal_dev_quiesce_dma(',
        spanLines: 22,
        note: ARCH_PROFILES[arch].dmaQuiesceDetail,
      },
      {
        label: 'virtio_diskd.c · 三卷 Badge 分区隔离',
        path: 'src/user/srv/virtio_diskd.c',
        highlightStart: 955,
        highlightEnd: 1002,
        anchor: 'resolve_volume(',
        spanLines: 45,
        note: '依据内核不可伪造的 Capability Badge 将 I/O 扇区严格裁剪至对应分区',
      },
      {
        label: 'blk_abi.h · 块设备 ABI',
        path: 'src/abi/blk_abi.h',
        highlightStart: 1,
        highlightEnd: 39,
        anchor: 'CAP_NAME_BLKD',
        spanLines: 39,
        note: '定义 BLK_VOL_XV6 / EXT2 / FAT32 分区 Badge 与零拷贝授权读写协议',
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
    gateText: () => '回收 UART0_IRQ & MMIO 映射',
    recoverySteps: ['回收 IRQ & MMIO', 'init 原位重启', '重授 DEV_ID_UART0', 'PING 恢复收发'],
    crashLoopSafe: false,
    crashLoopWarning:
      '对 uartd 触发连杀熔断会关闭串口驱动端点，终端输入输出将停止，需点击 RESET 恢复。建议优先在 ext2d / fat32d 上体验单服务熔断隔离。',
    sources: () => [
      {
        label: 'uartd.c · RX/TX 中断驱动与 4 KiB 缓冲',
        path: 'src/user/srv/uartd.c',
        highlightStart: 92,
        highlightEnd: 125,
        anchor: 'service_uart_hw(',
        spanLines: 34,
        note: '通过 dvmmap 映射 UART0 MMIO 并以 RX/TX 中断驱动与 4 KiB TX 环形缓冲向 consoled 异步通知',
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
};

export const TOPO_SOURCE_LINK: SourceLink = {
  label: 'ipc.c · EIPC_TOPO 单向拓扑截断',
  path: 'src/kernel/ipc/ipc.c',
  highlightStart: 909,
  highlightEnd: 928,
  anchor: 'ipc_check_topo_locked(',
  spanLines: 20,
  note: 'caller_tier >= recv_tier 直接返回 EIPC_TOPO，从内核机制彻底消除服务间同步循环死锁',
};

export const SH_SOURCES: SourceLink[] = [
  {
    label: 'sh.c · 用户态 Shell 主循环',
    path: 'src/user/bin/sh.c',
    highlightStart: 295,
    highlightEnd: 327,
    anchor: 'main(void)',
    spanLines: 33,
    note: '普通用户进程仅持有经 init 剥离后的命名 CAP_VFSD 能力，无任何硬件或监管权限',
  },
  {
    label: 'init.c · 剥离主控端点拉起 sh',
    path: 'src/user/srv/init.c',
    highlightStart: 782,
    highlightEnd: 795,
    anchor: 'int keep_vfs[1] = { vfs_cli_cap };',
    spanLines: 14,
    note: 'fork() 后在 execve("/sh") 前调用 close_all_except_list() 仅保留命名 CAP_VFSD',
  },
];

export const KERNEL_SOURCES = (arch: Arch): SourceLink[] => [
  TOPO_SOURCE_LINK,
  {
    label: 'ipc.c · AsyncCall 非阻塞 IPC 原语',
    path: 'src/kernel/ipc/ipc.c',
    highlightStart: 2512,
    highlightEnd: 2558,
    anchor: 'sys_ipc_acall(void)',
    spanLines: 46,
    note: '提供 ipc_acall / ipc_areap 非阻塞请求与收割原语，支撑单线程服务异步并发管线',
  },
  {
    label: `hal.c (${ARCH_PROFILES[arch].shortLabel}) · 硬件 DMA 静默`,
    path: ARCH_PROFILES[arch].halFile,
    highlightStart: ARCH_PROFILES[arch].halQuiesceLine,
    highlightEnd: ARCH_PROFILES[arch].halQuiesceLine + 20,
    anchor: 'hal_dev_quiesce_dma(',
    spanLines: 22,
    note: ARCH_PROFILES[arch].dmaQuiesceDetail,
  },
  {
    label: 'devmap.c · 受控 MMIO 设备映射',
    path: 'src/kernel/dev/devmap.c',
    highlightStart: 241,
    highlightEnd: 285,
    anchor: 'sys_dvmmap(void)',
    spanLines: 44,
    note: '仅允许经 init 显式 proc_set_priv() 授予 SYSCALL_MASK_DEV 与 dev_mask 的驱动进程通过 dvmmap() 映射指定外设 MMIO 页',
  },
  {
    label: 'proc.c · 进程退出硬件资源自动清理',
    path: 'src/kernel/core/proc.c',
    highlightStart: 688,
    highlightEnd: 724,
    anchor: 'kexit(int status)',
    spanLines: 36,
    note: 'kexit() 原子关闭能力、撤销 IRQ 委托、静默 DMA 并释放 pmem / MMIO 映射',
  },
];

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
    spec: 'SMP 3 · initramfs 8 服务就绪',
    rv64MonoSec: 0.36,
    rv64MicroSec: 0.18,
    rv64Speedup: '2.0×',
    la64MonoSec: 0.24,
    la64MicroSec: 0.16,
    la64Speedup: '1.5×',
  },
  {
    id: 'xv6fs',
    label: 'xv6fs 顺序读写',
    spec: '3 × 128 KiB (WAL + 128b bcache)',
    volume: 'xv6',
    rv64MonoSec: 7.04,
    rv64MicroSec: 1.62,
    rv64Speedup: '4.3×',
    rv64Ticks: '10t / 2t',
    la64MonoSec: 2.22,
    la64MicroSec: 0.95,
    la64Speedup: '2.3×',
    la64Ticks: '6t / 1t',
  },
  {
    id: 'ext2',
    label: 'ext2 顺序读写',
    spec: '3 × 256 KiB (16 KiB 批量 I/O)',
    volume: 'ext2',
    rv64MonoSec: 10.11,
    rv64MicroSec: 2.38,
    rv64Speedup: '4.2×',
    rv64Ticks: '14t / 5t',
    la64MonoSec: 3.11,
    la64MicroSec: 1.37,
    la64Speedup: '2.3×',
    la64Ticks: '8t / 3t',
  },
  {
    id: 'fat32',
    label: 'FAT32 顺序读写',
    spec: '3 × 256 KiB (LFN + 独立缓存)',
    volume: 'fat32',
    rv64MonoSec: 14.23,
    rv64MicroSec: 2.61,
    rv64Speedup: '5.5×',
    rv64Ticks: '16t / 5t',
    la64MonoSec: 4.38,
    la64MicroSec: 1.56,
    la64Speedup: '2.8×',
    la64Ticks: '9t / 2t',
  },
  {
    id: 'usertests',
    label: 'usertests -q 综合回归',
    spec: 'COW fork + 本地核 IPC 直移交',
    rv64MonoSec: 55.22,
    rv64MicroSec: 10.3,
    rv64Speedup: '5.4×',
    la64MonoSec: 35.51,
    la64MicroSec: 9.12,
    la64Speedup: '3.9×',
  },
];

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
    description: '17 项能力授权、命名表、EIPC_TOPO 死锁截断与 AsyncCall 非阻塞调用验证',
    refDuration: '~5s',
  },
  {
    id: 'svcrecovertest',
    title: 'svcrecovertest',
    cmd: 'svcrecovertest',
    description: '全 7 服务崩溃重启、blk+ext2 并发恢复与挂载/缓存洁净态幂等回归',
    refDuration: '~22s',
  },
  {
    id: 'fscktest',
    title: 'fscktest',
    cmd: 'fscktest',
    description: 'ext2 / FAT32 脏位挂载自愈、已挂载拒绝与孤儿回收验证',
    refDuration: '~3s',
  },
  {
    id: 'dvmmap_pmem',
    title: 'dvmmaptest + pmemtest',
    cmd: 'dvmmaptest; pmemtest',
    description: '普通用户进程非法 MMIO / 固定 DMA 页权限拒绝验证',
    refDuration: '~1s',
  },
];

// =========================================================================
// Static Least-Privilege Capability Contracts (verified against src/user/srv/init.c)
// =========================================================================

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

const INIT_LAUNCH_FS_SOURCE: SourceLink = {
  label: 'init.c · launch_fsd() 最小能力注入',
  path: 'src/user/srv/init.c',
  highlightStart: 473,
  highlightEnd: 493,
  anchor: 'launch_fsd(',
  spanLines: 22,
  note: '每个文件系统后端仅获得自身唯一 CAP_R 与带专属分区 Badge 的 virtio_diskd CAP_W，零 MMIO/IRQ/DMA 权限',
};

export const NODE_CAPABILITY_CONTRACTS: Record<SelectableNodeId, NodeCapabilityContract> = {
  init: {
    nodeId: 'init',
    tier: 0,
    tierText: 'Tier 0 (PROC_TIER_FREE · PID 1 监管根)',
    initFunction: 'bootstrap_core_services() · init.c',
    initSource: () => ({
      label: 'init.c · bootstrap_core_services() 控制面端点创建',
      path: 'src/user/srv/init.c',
      highlightStart: 719,
      highlightEnd: 753,
      anchor: 'bootstrap_core_services(void)',
      spanLines: 36,
      note: 'init 仅持有纯控制面 CAP_GRANT_R|W 主控端点，从不长期占用 CAP_R 或数据面 CAP_W',
    }),
    caps: [
      {
        capName: 'svc_eps[0..6]',
        targetEndpoint: '7 个核心服务端点',
        rights: ['CAP_GRANT_R', 'CAP_GRANT_W'],
        badgeRule: '0（纯控制面保活，不持有 CAP_R / CAP_W）',
        note: '服务退出后 ep->receiver 立即清零使调用方快速得 EIPC_DEAD，同时保持端点驻留供原位重启',
      },
      {
        capName: 'vfsd (CAP_NAME_VFSD)',
        targetEndpoint: 'svc_eps[SVC_VFS]',
        rights: ['CAP_W'],
        badgeRule: '0（标准客户端能力）',
        note: '用于 init 自身 stdio 与 fork("/sh") 时的唯一继承能力',
      },
    ],
    hwGrants: {
      mmio: () => '仅 devinfo() 查表 + dev_grant() 委托（自身不映射 MMIO）',
      irq: () => '仅 irq_grant() 委托（自身不绑定中断）',
      dma: '自身不分配 pmem DMA 页',
      kernelHooks: '专属特权：fork_svc() · proc_set_tier(100..255) · dev_grant() · irq_grant()',
    },
    denials: [
      'kkill() 显式拒绝终止 PID 1（initproc 硬保护）',
      'execve("/sh") 前调用 close_all_except_list() 剥离全部 7 枚主控端点',
      '自身不直接读写磁盘扇区或 UART 硬件寄存器',
    ],
    generationNote: 'PID 1 常驻不重启，作为所有用户态服务重启代次的监管根。',
  },
  vfsd: {
    nodeId: 'vfsd',
    tier: 110,
    tierText: 'Tier 110 (SVC_TIER_VFS)',
    initFunction: 'launch_vfsd() · init.c',
    initSource: () => ({
      label: 'init.c · launch_vfsd() 能力注入与代次递增',
      path: 'src/user/srv/init.c',
      highlightStart: 495,
      highlightEnd: 528,
      anchor: 'launch_vfsd(void)',
      spanLines: 34,
      note: '每次重启 vfsd 递增 vfs_client_epoch，使后端自动识别新会话并回收旧会话孤儿块',
    }),
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_VFS]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '接收来自 sh 与所有普通用户进程的 vfs_abi 请求及异步通知',
      },
      {
        capName: 'consoled',
        targetEndpoint: 'svc_eps[SVC_CONSOLE]',
        rights: ['CAP_W'],
        badgeRule: '0',
        note: '向下调用终端行规程读写 console',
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
        note: '可选卷能力：若 ext2d 已熔断则启动时不注入（隔离失效卷）',
      },
      {
        capName: 'fat32d',
        targetEndpoint: 'svc_eps[SVC_FAT32]',
        rights: ['CAP_W'],
        badgeRule: 'vfs_client_epoch (单调递增)',
        dynamicEpoch: true,
        optional: true,
        note: '可选卷能力：若 fat32d 已熔断则启动时不注入（隔离失效卷）',
      },
    ],
    hwGrants: {
      mmio: () => '无（grant_dev = 0，dvmmap 拒绝）',
      irq: () => '无（grant_irq = 0，irq_bind 拒绝）',
      dma: '禁止（pmem_alloc 拒绝）',
      kernelHooks: 'proc_hook_register()（fork/exit FD 生命周期）+ exec_bind()（ELF 流装载）',
    },
    denials: [
      '无 virtio_diskd (CAP_NAME_BLKD) 能力，无法绕过 FS 后端直访问磁盘',
      '无 uartd 能力，无法绕过 consoled 直接操控串口',
      'EIPC_TOPO 严禁向 Tier 0 / Tier 110 同步回呼',
    ],
    generationNote: '每次重启由 init 递增 vfs_client_epoch（按本会话重启次数推算与当前 Gen 一致），旧会话 FD 主动失效。',
  },
  xv6fsd: {
    nodeId: 'xv6fsd',
    tier: 120,
    tierText: 'Tier 120 (SVC_TIER_FS)',
    initFunction: 'launch_fsd(SVC_XV6FS, BLK_VOL_XV6) · init.c',
    initSource: () => INIT_LAUNCH_FS_SOURCE,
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
        badgeRule: 'BLK_VOL_XV6 (1)',
        note: '内核不可伪造盖戳 Badge=1，扇区读写被块驱动硬裁剪至根卷分区',
      },
    ],
    hwGrants: {
      mmio: () => '无（grant_dev = 0）',
      irq: () => '无（grant_irq = 0）',
      dma: '禁止（无硬件 DMA 权限）',
    },
    denials: [
      '无 CAP_NAME_VFSD 与终端能力，不可直连用户进程或控制台',
      '无法伪造 BLK_VOL_EXT2 / BLK_VOL_FAT32 越区读写其他卷',
      'EIPC_TOPO 禁止横向调用 ext2d/fat32d/consoled 或向上回呼 vfsd',
    ],
    generationNote: '原位重启后通过 initramfs 拉起，重放 WAL 日志并由 vfsd 原位重挂 /，子挂载存活。',
  },
  ext2d: {
    nodeId: 'ext2d',
    tier: 120,
    tierText: 'Tier 120 (SVC_TIER_FS)',
    initFunction: 'launch_fsd(SVC_EXT2, BLK_VOL_EXT2) · init.c',
    initSource: () => INIT_LAUNCH_FS_SOURCE,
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
        badgeRule: 'BLK_VOL_EXT2 (2)',
        note: '内核不可伪造盖戳 Badge=2，仅允许访问 ext2 分区区间',
      },
    ],
    hwGrants: {
      mmio: () => '无（grant_dev = 0）',
      irq: () => '无（grant_irq = 0）',
      dma: '禁止（无硬件 DMA 权限）',
    },
    denials: [
      '无法访问根卷 xv6fs 或 FAT32 分区扇区（Badge 单调性防篡改）',
      '无任何 MMIO / IRQ / DMA 或控制台输出权限',
      '5 秒内连崩 >5 次触发单服务熔断时，/ 与 /fat 零影响',
    ],
    generationNote: '每次原位重启推进挂载代次，由 vfsd 自动重挂 /mnt 并按 s_state 脏位触发 fsck 自愈。',
  },
  fat32d: {
    nodeId: 'fat32d',
    tier: 120,
    tierText: 'Tier 120 (SVC_TIER_FS)',
    initFunction: 'launch_fsd(SVC_FAT32, BLK_VOL_FAT32) · init.c',
    initSource: () => INIT_LAUNCH_FS_SOURCE,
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
        badgeRule: 'BLK_VOL_FAT32 (3)',
        note: '内核不可伪造盖戳 Badge=3，严格限定 FAT32 分区范围',
      },
    ],
    hwGrants: {
      mmio: () => '无（grant_dev = 0）',
      irq: () => '无（grant_irq = 0）',
      dma: '禁止（无硬件 DMA 权限）',
    },
    denials: [
      '无法访问根卷 xv6fs 或 ext2 分区扇区',
      '无任何 MMIO / IRQ / DMA 或控制台输出权限',
      '单服务熔断隔离后，/ 与 /mnt 持续正常工作',
    ],
    generationNote: '每次原位重启由 vfsd 自动重挂 /fat 并依 FAT[1] 脏位自动执行 fat32_fsck。',
  },
  consoled: {
    nodeId: 'consoled',
    tier: 120,
    tierText: 'Tier 120 (SVC_TIER_CONSOLE)',
    initFunction: 'launch_consoled() · init.c',
    initSource: () => ({
      label: 'init.c · launch_consoled() 零硬件特权注入',
      path: 'src/user/srv/init.c',
      highlightStart: 425,
      highlightEnd: 446,
      anchor: 'launch_consoled(void)',
      spanLines: 22,
      note: 'consoled 仅持 uartd CAP_W 与 vfsd CAP_N，彻底剥离硬件 MMIO 与中断权限',
    }),
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_CONSOLE]',
        rights: ['CAP_R'],
        badgeRule: '0（全局唯一接收权）',
        note: '接收 vfsd 的 console_abi 同步读写及 uartd 的 CAP_N 异步收发通知',
      },
      {
        capName: 'uartd',
        targetEndpoint: 'svc_eps[SVC_UART]',
        rights: ['CAP_W'],
        badgeRule: '0',
        note: '合法下行调用 Tier 130 串口驱动执行字节流收发',
      },
      {
        capName: 'vfsd',
        targetEndpoint: 'svc_eps[SVC_VFS]',
        rights: ['CAP_N'],
        badgeRule: '0（非阻塞异步通知）',
        note: '仅持 CAP_N 上报 RX/TX 水位事件，严禁 CAP_W 同步上呼（免死锁）',
      },
    ],
    hwGrants: {
      mmio: () => '无（零硬件特权）',
      irq: () => '无（零中断特权）',
      dma: '禁止（零 DMA 权限）',
    },
    denials: [
      '对 vfsd 仅持 CAP_N，调用 ipc_call/ipc_send 立即返回 EIPC_PERM',
      '无块设备与任何文件系统后端能力',
      '完全隔离 16550A 硬件寄存器细节',
    ],
    generationNote: '原位重启经 CONSOLE_OP_PING 门控上线，自动恢复规范行规程与 Ctrl-P/Ctrl-D 处理。',
  },
  virtio_diskd: {
    nodeId: 'virtio_diskd',
    tier: 130,
    tierText: 'Tier 130 (SVC_TIER_DRV · 纯叶子驱动)',
    initFunction: 'launch_virtio_diskd() · init.c',
    initSource: () => ({
      label: 'init.c · launch_virtio_diskd() 硬件委托与单能力注入',
      path: 'src/user/srv/init.c',
      highlightStart: 449,
      highlightEnd: 470,
      anchor: 'launch_virtio_diskd(void)',
      spanLines: 22,
      note: 'virtio_diskd 仅获唯一入站 CAP_R 与 DEV_ID_BLK0 / blk_irq 独占硬件委托，0 出站 IPC 能力',
    }),
    caps: [
      {
        capName: 'self',
        targetEndpoint: 'svc_eps[SVC_BLK]',
        rights: ['CAP_R'],
        badgeRule: '0（入站校验调用方 Badge: 1/2/3）',
        note: '唯一入站能力，依据内核盖戳 Badge 将扇区强裁剪到 xv6/ext2/FAT32 分区',
      },
    ],
    hwGrants: {
      mmio: (arch) => `DEV_ID_BLK0 · dvmmap (${ARCH_PROFILES[arch].blkBus})`,
      irq: (arch) => `blk_irq · irq_bind (${ARCH_PROFILES[arch].irqCtrl})`,
      dma: 'pmem_alloc 固定物理 DMA 页（退出时 HAL 硬件静默回读确认后才回收）',
    },
    denials: [
      '0 出站 IPC 能力（无法主动发起任何跨服务同步调用或异步通知）',
      '无 DEV_ID_UART0 授权，无法映射串口寄存器或劫持 UART0_IRQ',
      '无文件路径/目录/inode 等上层语义认知',
    ],
    generationNote: '崩溃退出时 kexit() 先确认硬件 DMA 停机再回收 IRQ/MMIO/pmem，init 重授硬件并经 BLK_OP_PING 上线。',
  },
  uartd: {
    nodeId: 'uartd',
    tier: 130,
    tierText: 'Tier 130 (SVC_TIER_DRV · 串口叶子驱动)',
    initFunction: 'launch_uartd() · init.c',
    initSource: () => ({
      label: 'init.c · launch_uartd() 串口独占委托',
      path: 'src/user/srv/init.c',
      highlightStart: 402,
      highlightEnd: 422,
      anchor: 'launch_uartd(void)',
      spanLines: 21,
      note: 'uartd 独占 DEV_ID_UART0 与 uart_irq，仅持 consoled CAP_N 异步上报 RX/TX 事件',
    }),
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
        note: '中断到达后通过 CAP_N 异步唤醒 consoled，严禁同步上呼',
      },
    ],
    hwGrants: {
      mmio: () => 'DEV_ID_UART0 · dvmmap (16550A MMIO)',
      irq: (arch) => `uart_irq · irq_bind (${ARCH_PROFILES[arch].irqCtrl})`,
      dma: '无（串口为 PIO 中断驱动，不使用 pmem DMA）',
    },
    denials: [
      '无任何 CAP_W 出站同步调用能力，杜绝驱动层反向阻塞上层',
      '无 DEV_ID_BLK0 授权，无法访问 VirtIO 块设备或磁盘数据',
      '崩溃后内核自动回收 UART0_IRQ & MMIO 映射再交由新代次实例接管',
    ],
    generationNote: '重启时内核先解绑旧实例中断与 MMIO，init 重新委托 DEV_ID_UART0 并 PING 验活。',
  },
  sh: {
    nodeId: 'sh',
    tier: 0,
    tierText: 'Tier 0 (PROC_TIER_FREE · 普通用户进程)',
    initFunction: 'main() execve("/sh") 前能力剥离 · init.c',
    initSource: () => ({
      label: 'init.c · 剥离主控端点拉起 sh',
      path: 'src/user/srv/init.c',
      highlightStart: 788,
      highlightEnd: 801,
      anchor: 'int keep_vfs[1] = { vfs_cli_cap };',
      spanLines: 14,
      note: 'fork() 后在 execve("/sh") 前关闭除 CAP_NAME_VFSD 外的所有能力槽，彻底隔离监管权限',
    }),
    caps: [
      {
        capName: 'vfsd (CAP_NAME_VFSD)',
        targetEndpoint: 'svc_eps[SVC_VFS]',
        rights: ['CAP_W'],
        badgeRule: '0（仅此唯一预置能力）',
        note: 'ulib 通过 ipc_cap_find("vfsd") 动态解析，所有 POSIX 文件/终端调用均经此端点',
      },
    ],
    hwGrants: {
      mmio: () => '禁止（dvmmap / devinfo / dev_grant 全部拒绝）',
      irq: () => '禁止（默认拒绝硬件 IRQ 绑定与委托）',
      dma: '禁止（pmem_alloc 全部拒绝）',
    },
    denials: [
      '无任何 init 控制面主控端点（CAP_GRANT_* 已被剥离且 fork 自动 CLOFORK）',
      '无法直接调用 xv6fsd / ext2d / fat32d / virtio_diskd / consoled / uartd',
      'proc_set_tier() 禁止申请服务保留层 100..255',
    ],
    generationNote: '非守护进程不受 5 秒熔断约束；被强杀或 vfsd 重建后由 init 自动重新拉起新会话。',
  },
  kernel: {
    nodeId: 'kernel',
    tier: null,
    tierText: 'S-Mode / PLV0 纯机制微内核 TCB',
    initFunction: '纯机制仲裁层 · ipc.c / irq.c / devmap.c / proc.c',
    initSource: () => TOPO_SOURCE_LINK,
    caps: [
      {
        capName: 'ipc_cap 能力表',
        targetEndpoint: 'NIPC_EP=64 · 每进程 NOIPC=16',
        rights: ['CAP_R', 'CAP_W', 'CAP_N', 'CAP_GRANT_R', 'CAP_GRANT_W'],
        badgeRule: '内核强制盖戳 badge & sender_pid（用户态不可伪造）',
        note: '能力严格限于 IPC 端点通信权，绝不混入设备/IRQ/任务对象',
      },
    ],
    hwGrants: {
      mmio: (arch) => `devmap.c 白名单校验 · ${ARCH_PROFILES[arch].blkBus}`,
      irq: (arch) => `irq.c 默认拒绝路由 · ${ARCH_PROFILES[arch].irqCtrl}`,
      dma: 'pmem.c 固定物理页 + HAL 硬件 DMA 静默回读门禁（失败即永久隔离）',
      kernelHooks: '零文件系统/块/终端策略代码（由 ELF 符号门禁实时检验）',
    },
    denials: [
      'EIPC_TOPO 内核强制截断同层/逆向同步 IPC，消除死锁',
      '单 CAP_R 唯一性与 CLOFORK（CAP_R / CAP_GRANT_* 不可跨 fork 继承）',
      'kexit() 原子关闭能力、撤中断、静默 DMA、回收 pmem/MMIO',
    ],
    generationNote: '内核作为唯一受信任计算基（TCB）全程常驻，不承载任何易崩文件系统或外设驱动策略。',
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

export const IPC_LAB_CATALOG: Record<IpcLabCaseId, IpcLabCaseMeta> = {
  badge: {
    id: 'badge',
    index: '01',
    title: '能力权限与防伪造 Badge',
    category: 'attack',
    categoryLabel: '攻防验真',
    tagline: '单 CAP_R · CLOFORK · Badge 单调性与内核盖戳',
    summary:
      '实机验证纯控制面工厂句柄不可直收发、第二枚 CAP_R 遭 EIPC_BUSY 拒绝、scoped CAP_GRANT_W 禁止篡改/清零 Badge、fork 自动剥离管理能力，以及客户端伪造 req.badge=0xDEADBEEF 被内核强制覆写为 0xCAFE1234。',
    syscalls: ['ipc_ep_create', 'ipc_cap_mint', 'ipc_call', 'ipc_recv', 'fork'],
    sources: [
      {
        label: 'ipc.c · sys_ipc_cap_mint 权限与 Badge 单调性',
        path: 'src/kernel/ipc/ipc.c',
        highlightStart: 1964,
        highlightEnd: 2028,
        anchor: 'sys_ipc_cap_mint(void)',
        spanLines: 64,
        note: '强制校验单 CAP_R 唯一性及非零 scoped badge 不可篡改/清零',
      },
      {
        label: 'ipcdemo.c · demo_badge 实机攻防用例',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 160,
        highlightEnd: 270,
        anchor: 'demo_badge(void)',
        spanLines: 110,
        note: '用户态调用现有 syscall 实机验证 6 项能力边界',
      },
    ],
  },
  topo: {
    id: 'topo',
    index: '02',
    title: 'EIPC_TOPO 分层死锁截断',
    category: 'attack',
    categoryLabel: '攻防验真',
    tagline: 'Tier 20→30 放行 · 30→20 / 20→20 截断 · CAP_N 上行合法',
    summary:
      '实机验证普通用户越权申请服务层 Tier 110 遭拒、Tier 锁定后一次写入不可修改、构建 Client(0)→Mid(20)→Leaf(30) 真实子进程 DAG，验证合法下行成功、逆向/同层/自呼即时返回 EIPC_TOPO (-7)，并证实 CAP_N 异步通知合法上行。',
    syscalls: ['proc_set_tier', 'proc_get_tier', 'ipc_call', 'ipc_notify'],
    sources: [
      TOPO_SOURCE_LINK,
      {
        label: 'ipcdemo.c · demo_topo 实机 DAG 攻防',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 275,
        highlightEnd: 415,
        anchor: 'demo_topo(void)',
        spanLines: 140,
        note: '在不修改内核前提下使用用户子层 1..99 复现完整分层截断与 CAP_N 上报',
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
        highlightStart: 2333,
        highlightEnd: 2405,
        anchor: 'sys_ipc_grant_copy(void)',
        spanLines: 72,
        note: '校验 rcvid 代次、方向权限位（R/W）与偏移长度溢出后跨页表直接拷贝',
      },
      {
        label: 'ipcdemo.c · demo_grant 实机攻防用例',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 420,
        highlightEnd: 540,
        anchor: 'demo_grant(void)',
        spanLines: 120,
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
    tagline: '6 笔并发非阻塞提交 · 乱序 Cookie 收割 · 崩溃 1:1 EIPC_DEAD',
    summary:
      '同一模拟慢 I/O 服务处理 6 笔请求：同步 ipc_call 逐笔阻塞约 6 ticks，而 ipc_acall/ipc_areap 一次性非阻塞压入全部 6 笔（服务端先收齐 6 笔再逆序回包），将耗时压缩至 ~1 tick，并验证服务中途崩溃时 3/3 确定性收割 EIPC_DEAD。',
    syscalls: ['ipc_call_grant', 'ipc_acall', 'ipc_areap', 'ipc_recv'],
    sources: [
      {
        label: 'ipc.c · sys_ipc_acall 非阻塞提交原语',
        path: 'src/kernel/ipc/ipc.c',
        highlightStart: 2512,
        highlightEnd: 2565,
        anchor: 'sys_ipc_acall(void)',
        spanLines: 54,
        note: '零堆分配静态异步槽池（NIPC_ASYNC=128），配合 IPC_NOTIFY_ASYNC 水平触发收割',
      },
      {
        label: 'ipcdemo.c · demo_async 同步/异步实测对比',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 545,
        highlightEnd: 710,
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
    tagline: '2000 轮实机往返 (96B/40B) · 直观量化微内核传输开销',
    summary:
      '在当前实机 QEMU 连续执行 2000 轮 96B/40B 双向往返，对比直接走内核 ipc_call + ipc_reply_recv 直移交与经由 vfsd 转发的 POSIX pipe(write/read)，实测揭示纯机制 IPC 传输层本身的极低路径成本。',
    syscalls: ['ipc_call', 'ipc_reply_recv', 'pipe', 'read', 'write'],
    sources: [
      {
        label: 'ipcdemo.c · demo_bench 2000 轮往返对比',
        path: 'src/user/tests/ipcdemo.c',
        highlightStart: 715,
        highlightEnd: 855,
        anchor: 'demo_bench(void)',
        spanLines: 140,
        note: '预热后连续 2000 轮直连 IPC 与 VFS Pipe 实机计时',
      },
      {
        label: 'ipc.c · sys_ipc_call_grant / 同步快速直移交',
        path: 'src/kernel/ipc/ipc.c',
        highlightStart: 2192,
        highlightEnd: 2230,
        anchor: 'sys_ipc_call_grant(void)',
        spanLines: 38,
        note: '微内核同步调用热路径零 kalloc 分配',
      },
    ],
  },
};
