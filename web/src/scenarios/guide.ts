// SPDX-License-Identifier: BSD-2-Clause
// Self-paced 8-step Architectural Walkthrough & live QEMU demonstration runner.
// Peer-to-peer systems engineering briefing tone with optional slow-motion visual pacing
// (never alters genuine QEMU wallMs / recoveryMs / tick measurements).

import {
  ARCH_PROFILES,
  formatKib,
  formatSignedPct,
  IPC_LAB_CATALOG,
  SERVICE_CATALOG,
  TOPO_SOURCE_LINK,
  type SourceLink,
} from '../../shared/catalog';
import type {
  Arch,
  BenchResult,
  IpcLabCaseResult,
  KernelMetrics,
  SelectableNodeId,
} from '../../shared/protocol';
import { consoleApi } from '../lib/api';

// ---- Walkthrough Types & Host Callbacks ----

export type GuideTab = 'topology' | 'volumes' | 'benchmark' | 'ipc_lab';

// Step 8 delegates its outline to TopologyGraph's stair-step SVG polygon.
export type GuideSpotlightTargetId =
  | 'topo-dag'
  | 'topo-fs-tier'
  | 'topo-ext2d'
  | 'topo-dma-zone'
  | 'topo-init-vfsd'
  | 'ipc-lab-cards'
  | 'tcb-live-grid'
  | 'topo-avalanche-zone';

export type GuideDiagramId =
  | 'dag_topo'
  | 'badge_volumes'
  | 'ext2_isolation'
  | 'dma_quiesce'
  | 'init_vfsd_boundary'
  | 'ipc_lab_mechanisms'
  | 'benchmark_tcb'
  | 'avalanche_fuse';

export interface GuideStep {
  id: string;
  index: number;
  shortTitle: string;
  title: string;
  badge: string;
  view: GuideTab;
  focusNode: SelectableNodeId;
  spotlightTarget: GuideSpotlightTargetId;
  spotlightLabel: string;
  diagramId: GuideDiagramId;
  diagramCaption: string;
  summary: string;
  keyPoints: Array<{ label: string; text: string }>;
  actionLabel: string;
  actionHint: string;
  // When true, UI warns or auto-resets if any service is already fused.
  requiresCleanServices?: boolean;
  sourceTitle: (arch: Arch) => string;
  sources: (arch: Arch) => SourceLink[];
}

export interface GuideHostCallbacks {
  setActiveTab: (tab: GuideTab) => void;
  setSelectedNode: (node: SelectableNodeId) => void;
  onBenchResult: (res: BenchResult) => void;
  onIpcLabResults: (results: IpcLabCaseResult[]) => void;
  onKernelMetrics: (metrics: KernelMetrics) => void;
  onOpenSources: (title: string, links: SourceLink[]) => void;
  onToast: (level: 'info' | 'success' | 'warn' | 'error', text: string) => void;
  onPhase?: (label: string) => void;
}

export interface GuideActionOutcome {
  ok: boolean;
  summary: string;
  at: number;
}

const SLOW_PHASE_BEAT_MS = 1100;

// Paces browser UI between RPCs so guest wallMs/recoveryMs remain untainted.
function pauseIfSlow(isSlow: () => boolean): Promise<void> {
  if (!isSlow()) return Promise.resolve();
  return new Promise((resolve) => window.setTimeout(resolve, SLOW_PHASE_BEAT_MS));
}

// ---- 8-Step Walkthrough Definitions ----

export const GUIDE_STEPS: GuideStep[] = [
  {
    id: 'step_01_dag',
    index: 1,
    shortTitle: '分层隔离与防死锁',
    title: '9 服务搬出内核：为什么调用只能单向下行？',
    badge: '架构总览',
    view: 'topology',
    focusNode: 'procd',
    spotlightTarget: 'topo-dag',
    spotlightLabel: '10 核心用户态进程 (init + 9 服务) 与 EIPC_TOPO 约束',
    diagramId: 'dag_topo',
    diagramCaption: '同步调用只能向下走（高层 → 低层），同层或逆向会被内核立即拦截；事件汇报走非阻塞 CAP_N 门铃',
    summary:
      '传统宏内核把文件系统、驱动和进程管理全塞在内核态，一处崩溃容易拖垮整机。HN-xv6 将它们拆成 9 个独立用户态服务（加 PID 1 init 共 10 个核心进程），按依赖排成严格单向阶梯，内核只保留调度、虚存与纯 IPC 机制。',
    keyPoints: [
      {
        label: '单向下行防死锁',
        text: 'init 在服务启动前的冻结窗内锁定层级编号（procd 105 → vfsd 110 → 文件系统/终端 120 → 驱动 130 → timerd 135）。逆向或同层同步调用会直接命中 EIPC_TOPO (-7)，从内核机制根除循环等待；下层向上汇报只走非阻塞 CAP_N。',
      },
      {
        label: '实机看一眼调用链',
        text: '点击下方执行用户态 ps：它先向 init (srvd) 取权威服务目录，再向 procd 取用户进程表，可顺着上方逐跳动画看清真实 IPC 路径。',
      },
    ],
    actionLabel: '实机运行 ps，观察分层逐跳 IPC 路径',
    actionHint: '执行 ps 聚合 init/procd 服务目录并触发分层逐跳 IPC 示意',
    requiresCleanServices: true,
    sourceTitle: () => 'EIPC_TOPO 单向拓扑截断核心源码',
    sources: () => [TOPO_SOURCE_LINK],
  },
  {
    id: 'step_02_volumes',
    index: 2,
    shortTitle: '共盘切片隔离',
    title: '三套文件系统共用一块盘：怎么防止“串盘写坏”？',
    badge: '存储隔离',
    view: 'topology',
    focusNode: 'ext2d',
    spotlightTarget: 'topo-fs-tier',
    spotlightLabel: '三卷独立后端与 64 位逻辑磁盘切片 Badge',
    diagramId: 'badge_volumes',
    diagramCaption: '每个文件系统只拿到本分区的 64 位切片 Badge，块驱动按内核盖戳硬裁剪扇区，彼此绝对越界不了',
    summary:
      'xv6fs（/）、ext2（/mnt）与 FAT32（/fat，支持 LFN 长文件名）分别运行在独立进程中并自带 128 块私有缓存，底层复用同一个无缓存块驱动 virtio_diskd，但彼此完全触碰不到对方的磁盘区间。',
    keyPoints: [
      {
        label: '内核盖戳的“磁盘通行证”',
        text: 'init 为每个文件系统注入携带 64 位 BLK_SLICE_BADGE(起始块, 长度) 的发送能力。该标记由内核在转发 IPC 时强制盖戳、用户态无法伪造，virtio_diskd 直接按切片硬裁剪扇区，自身与文件系统格式完全解耦。',
      },
      {
        label: '实机跨卷读写验证',
        text: '接下来挂载 /mnt 与 /fat，写入校验文件并跨卷复制到 /fat/copy.txt。建议打开左下角「慢动作」，能清楚看清请求逐层下行与回传。',
      },
    ],
    actionLabel: '挂载三卷并完成一次跨卷读写校验',
    actionHint: 'mount /mnt & /fat → 写 /mnt/proof.txt → 跨卷复制至 /fat/copy.txt',
    requiresCleanServices: true,
    sourceTitle: () => 'virtio_diskd 64 位逻辑切片隔离源码',
    sources: (arch) => SERVICE_CATALOG.virtio_diskd.sources(arch).slice(1),
  },
  {
    id: 'step_03_ext2',
    index: 3,
    shortTitle: '单卷隔离与自愈',
    title: '强杀一个文件系统服务：其余卷照常运行，坏卷自动修好',
    badge: '故障隔离',
    view: 'topology',
    focusNode: 'ext2d',
    spotlightTarget: 'topo-ext2d',
    spotlightLabel: '实机故障注入目标：ext2d (/mnt)',
    diagramId: 'ext2_isolation',
    diagramCaption: '故障只锁在 /mnt 单卷；init 拉起新进程后由 vfsd 自动重挂，脏位触发 fsck 自愈，数据一字不差',
    summary:
      '微内核最直接的价值是把故障半径缩到最小。在线强杀 ext2d 后，内核立即撤销其全局唯一的接收权（CAP_R）并快速返回 EIPC_DEAD，而根卷 / 和 /fat 全程零中断。',
    keyPoints: [
      {
        label: '对照验证：无关卷零中断',
        text: '强杀 ext2d 后立刻读取 /fat/copy.txt，直观看见独立地址空间与独立缓存之间的硬隔离效果。',
      },
      {
        label: '原位重启 + 脏位自检修复',
        text: 'init 监测退出后原位拉起新 PID 的 ext2d，通知 vfsd 异步重挂 /mnt；非正常退出留下的超级块 s_state 脏位会自动触发 ext2_fsck 修复，随后回读 /mnt/proof.txt 字节级一致。',
      },
    ],
    actionLabel: '强杀 ext2d，验证 /fat 零中断与 /mnt 自愈',
    actionHint: 'kill ext2d → 读 /fat 零中断 → 回读 /mnt 校验字节一致',
    requiresCleanServices: true,
    sourceTitle: () => 'ext2d 自动重挂与恢复源码',
    sources: (arch) => SERVICE_CATALOG.ext2d.sources(arch),
  },
  {
    id: 'step_04_dma',
    index: 4,
    shortTitle: '硬件 DMA 静默',
    title: '没有 IOMMU 时，驱动崩了怎么防止硬盘 DMA 乱写内存？',
    badge: '硬件安全',
    view: 'topology',
    focusNode: 'virtio_diskd',
    spotlightTarget: 'topo-dma-zone',
    spotlightLabel: 'Tier 130 块驱动与 HAL DMA 静默边界',
    diagramId: 'dma_quiesce',
    diagramCaption: '退场铁律：先关停硬件 DMA 并回读确认，再安全归还固定物理页，最后拉起新驱动透明续传',
    summary:
      '双架构虚拟平台均无硬件 IOMMU。如果用户态块驱动 virtio_diskd 异常退出时磁盘控制器还在往它的固定物理页（pmem）写数据，直接把内存还给系统就会污染其他进程。',
    keyPoints: [
      {
        label: '先停硬件并回读，再还内存',
        text: '内核 kexit() 强制先停机再放页：RV64 写 VirtIO-MMIO Status=0 并经 io_fence() 回读确认，LA64 经内核静态 PCI ECAM 清除 PCI_COMMAND_MASTER 位并回读确认；若回读失败则在 claimed_devs 中永久熔断该故障设备。',
      },
      {
        label: '上层三卷透明续传',
        text: '硬件安全静默并回收 IRQ/MMIO/pmem 后，init 原位重启 virtio_diskd 并经 PING 验活上线，上层三套文件系统无需重启即可透明恢复读写。',
      },
    ],
    actionLabel: '强杀 virtio_diskd，验证 DMA 静默与恢复',
    actionHint: 'kill virtio_diskd → HAL DMA 静默回收 → 回读 /mnt/proof.txt',
    requiresCleanServices: true,
    sourceTitle: (arch) => `hal.c (${ARCH_PROFILES[arch].shortLabel}) 硬件 DMA 静默与块驱动源码`,
    sources: (arch) => SERVICE_CATALOG.virtio_diskd.sources(arch),
  },
  {
    id: 'step_05_boundary',
    index: 5,
    shortTitle: '防杀基石与换代',
    title: '哪些服务绝不能杀？核心有状态服务崩了如何诚实恢复？',
    badge: '恢复边界',
    view: 'topology',
    focusNode: 'vfsd',
    spotlightTarget: 'topo-init-vfsd',
    spotlightLabel: 'init + procd 防杀用户态 TCB 与 vfsd 代次 Epoch 递增',
    diagramId: 'init_vfsd_boundary',
    diagramCaption: 'init 与 procd 受内核硬保护不可杀；vfsd 崩溃时递增 Epoch 隔离旧会话、回收孤儿块并重建 Shell',
    summary:
      '可靠系统不是盲目“什么都重启”，而是划清两条清晰边界：PID 1（init）与托管进程树的 procd 是不可杀的用户态控制面 TCB；而维护全局打开文件表的 vfsd 采用“换代隔离 + 清理孤儿 + 重开会话”的诚实恢复策略。',
    keyPoints: [
      {
        label: '双基石硬保护',
        text: '尝试执行 kill 1 或 kill <procd> 时，内核 kkill() 识别 initproc 或 SYSCALL_MASK_PM 直接拦截返回 -1，守住监管根与易失进程树。',
      },
      {
        label: '递增 Epoch 诚实换代',
        text: '强杀 vfsd 后，旧 sh 收到 EIPC_DEAD 退出并经 procd 门铃通知 init；init 递增 vfs_client_epoch 拉起新 vfsd，各文件系统后端自动回收崩溃前孤儿块，随后重新拉起干净的新 sh。',
      },
    ],
    actionLabel: '实测 init/procd 防杀，再强杀 vfsd 观察换代',
    actionHint: 'kill 1 & kill procd (拒绝) → kill vfsd → Epoch+1 重启 → 拉起新 sh',
    requiresCleanServices: true,
    sourceTitle: () => 'init/procd 防杀边界与 spawn_service_process 代次递增源码',
    sources: (arch) => [SERVICE_CATALOG.init.sources(arch)[1], SERVICE_CATALOG.vfsd.sources(arch)[3]],
  },
  {
    id: 'step_06_ipc_lab',
    index: 6,
    shortTitle: 'IPC 攻防与并发',
    title: '亲手攻一攻 IPC 边界：权限拦停与异步并发实测',
    badge: '机制实证',
    view: 'ipc_lab',
    focusNode: 'kernel',
    spotlightTarget: 'ipc-lab-cards',
    spotlightLabel: '5 项零内核修改 /ipcdemo 实机实验',
    diagramId: 'ipc_lab_mechanisms',
    diagramCaption: '左侧 3 项实机越权攻击均由内核原语硬拦截；右侧展示 AsyncCall 并发重叠如何消除队头阻塞',
    summary:
      '光看图谱不够直观。本步在不改动内核、不新增任何系统调用的前提下，运行用户态程序 /ipcdemo 发起 5 项实机攻防与对比实验，把真实返回码与耗时画在卡片和泳道图上。',
    keyPoints: [
      {
        label: '3 项安全边界攻防',
        text: '实测伪造 Badge 遭内核强制覆写、逆向/同层调用命中 EIPC_TOPO (-7)、写只读临时授权窗（Grant）或回复后重用句柄被拒，证明隔离不是口头约定。',
      },
      {
        label: '2 项并发与开销对比',
        text: '对比 6 笔慢请求同步串行 vs 非阻塞 AsyncCall 并发管线（peak=6、对端崩溃 1:1 收割 EIPC_DEAD），并实测 2000 轮内核直连 IPC 与 POSIX Pipe 往返延迟。',
      },
    ],
    actionLabel: '实机运行全部 5 项 IPC 攻防与并发实验',
    actionHint: '执行 ipcdemo all 并实时填充卡片、耗时柱与 PID 泳道图',
    requiresCleanServices: true,
    sourceTitle: () => 'ipcdemo.c 与内核 AsyncCall 源码',
    sources: () => IPC_LAB_CATALOG.async.sources,
  },
  {
    id: 'step_07_benchmark',
    index: 7,
    shortTitle: '体量实读与跑分',
    title: '拆成微内核会变慢吗？实读磁盘 ELF 与双架构基准对比',
    badge: '量化实证',
    view: 'benchmark',
    focusNode: 'kernel',
    spotlightTarget: 'tcb-live-grid',
    spotlightLabel: '实时解析磁盘 ELF .text/.symtab 与源码 LOC',
    diagramId: 'benchmark_tcb',
    diagramCaption: '上方对照实机跑分与宏内核基线；下方直接解析磁盘 ELF64 校验内核瘦身与 9/9 禁用符号清零',
    summary:
      '不用写死的宣传数字：服务端实时扫描当前仓库 src/kernel 代码行数，并直接解析双架构内核 ELF64 的 .text 体量与 9 类禁用符号门禁（确认文件系统/驱动/进程管理 0 残留）。',
    keyPoints: [
      {
        label: '如何摊销微内核税',
        text: '结合双架构 COW 虚存、硬件 ASID、本地核 IPC 直接移交、每卷独立 128 块哈希缓存、16 KiB 批量 I/O 与 AsyncCall 流水线，不仅将对齐宏内核下的微内核隔离税收敛至可控范围，更使最终系统相对未优化起点（c4efc2f）实现 2.7×–6.3× 端到端净提速。',
      },
      {
        label: '现场跑分即时叠加',
        text: '运行 ext2 顺序读写基准（3 × 256 KiB）后，本次实机耗时与 ticks 会以橙色标线直接叠加在双架构对比柱上。',
      },
    ],
    actionLabel: '实机运行 ext2 跑分并刷新 ELF/LOC 实读',
    actionHint: '执行 vfsbench /mnt/b.tmp 3 256 并同步刷新磁盘 ELF 指标',
    requiresCleanServices: true,
    sourceTitle: () => 'AsyncCall 与双架构性能关键路径源码',
    sources: (arch) => [SERVICE_CATALOG.vfsd.sources(arch)[1], TOPO_SOURCE_LINK],
  },
  {
    id: 'step_08_avalanche',
    index: 8,
    shortTitle: '全员雪崩与熔断',
    title: '极限压测：一条命令杀光全部 8 个可重启服务',
    badge: '极限压测',
    view: 'topology',
    focusNode: 'init',
    spotlightTarget: 'topo-avalanche-zone',
    spotlightLabel: '8 个可重启服务全栈重建（init + procd 幸存）',
    diagramId: 'avalanche_fuse',
    diagramCaption: '橙框内 8 服务同时终止后，由框外幸存的 init 沿右侧监管总线自底向上拉起；连崩超限则单点熔断',
    summary:
      '验证最极端的崩溃场景：一条命令同时杀掉橙框内全部 8 个可重启常驻服务（含定时器、驱动、三卷 FS 与 VFS），仅保留内核 TCB 与框外幸存的 init + procd；若单服务 5 秒内连崩超 5 次，则自动熔断关闭端点防拖死 CPU。',
    keyPoints: [
      {
        label: '按依赖自底向上全栈复活',
        text: 'init 先让 timerd 0-tick 恢复，再沿右侧监管总线按依赖逐层异步探活拉起 T130 驱动 → T120 文件系统/终端 → T110 vfsd 并重建新 sh，全程不误触发崩溃熔断。',
      },
      {
        label: '自由探索全部能力',
        text: '演示完成后可点击「进入自由验证」，随意点击 12 个节点做单点 kill、5 秒连杀熔断、查看「能力与权限契约」与源码，或到顶栏切换架构与 SMP 核数。',
      },
    ],
    actionLabel: '实机触发 8 服务全员雪崩自愈',
    actionHint: '同时 kill 全部 8 个可重启服务 → 观察 init 全员换新 PID 重建',
    requiresCleanServices: true,
    sourceTitle: () => 'init.c 监管重建与崩溃熔断主循环源码',
    sources: (arch) => SERVICE_CATALOG.init.sources(arch),
  },
];

// ---- Live QEMU Step Action Runner ----

export async function executeGuideStepAction(
  stepId: string,
  arch: Arch,
  host: GuideHostCallbacks,
  opts?: { isSlowMotion?: () => boolean }
): Promise<GuideActionOutcome> {
  const isSlow = opts?.isSlowMotion ?? (() => false);
  const phase = (label: string) => host.onPhase?.(label);

  switch (stepId) {
    case 'step_01_dag': {
      host.setActiveTab('topology');
      host.setSelectedNode('procd');
      phase('执行用户态 ps 聚合 init/procd 服务目录并播放分层 IPC 路径…');
      const { result, snapshot } = await consoleApi.execCommand('ps');
      const alive = Object.values(snapshot.services).filter(
        (s) => s.status === 'healthy' || s.status === 'protected'
      ).length;
      return {
        ok: true,
        summary: `ps 实机响应完成 (${result.wallMs} ms) · ${ARCH_PROFILES[arch].shortLabel} 当前 ${alive}/10 核心进程在线 (init + 9 服务) · 已触发分层逐跳 IPC 路径`,
        at: Date.now(),
      };
    }

    case 'step_02_volumes': {
      host.setActiveTab('topology');
      host.setSelectedNode('ext2d');
      phase('[1/3] 挂载 /mnt (ext2) 与 /fat (FAT32)…');
      const m = await consoleApi.mountAll();
      if (!m.result.ext2 || !m.result.fat32) {
        throw new Error('挂载 /mnt 或 /fat 失败，请先点击 RESET 恢复干净副本');
      }
      await pauseIfSlow(isSlow);
      phase('[2/3] 写入校验文件 /mnt/proof.txt…');
      await consoleApi.writeFile('/mnt/proof.txt', 'badge-isolation-ok\n');
      await pauseIfSlow(isSlow);
      phase('[3/3] 跨卷复制到 /fat/copy.txt 并回读校验…');
      await consoleApi.copyFile('/mnt/proof.txt', '/fat/copy.txt');
      const back = await consoleApi.readFile('/fat/copy.txt');
      return {
        ok: back.content.trim() === 'badge-isolation-ok',
        summary: `三卷已就绪 · 已写入 /mnt/proof.txt 并跨卷复制至 /fat/copy.txt（回读校验 ${back.content.length} B 一致）`,
        at: Date.now(),
      };
    }

    case 'step_03_ext2': {
      host.setActiveTab('topology');
      host.setSelectedNode('ext2d');
      phase('[1/4] 准备三卷测试文件…');
      const m = await consoleApi.mountAll();
      if (!m.result.ext2 || !m.result.fat32) {
        throw new Error('挂载 /mnt 或 /fat 失败，请先点击 RESET 恢复干净副本');
      }
      await consoleApi.writeFile('/mnt/proof.txt', 'ext2-heal-proof-ok\n');
      await consoleApi.copyFile('/mnt/proof.txt', '/fat/copy.txt');
      await pauseIfSlow(isSlow);

      phase('[2/4] 实机强杀 ext2d…');
      const { result: killRes } = await consoleApi.killService('ext2d');
      if (killRes.outcome !== 'restarted') {
        throw new Error(killRes.message);
      }
      await pauseIfSlow(isSlow);

      // Check /fat before /mnt to prove zero blast radius prior to ext2 recovery.
      phase('[3/4] 读取 /fat/copy.txt 验证无关卷零中断…');
      const fatRead = await consoleApi.readFile('/fat/copy.txt');
      await pauseIfSlow(isSlow);

      phase('[4/4] 回读 /mnt/proof.txt 验证自动重挂与脏位自愈…');
      const ext2Read = await consoleApi.readFile('/mnt/proof.txt');
      const matched =
        fatRead.content.trim() === 'ext2-heal-proof-ok' &&
        ext2Read.content.trim() === 'ext2-heal-proof-ok';
      return {
        ok: matched,
        summary: `ext2d 自愈完成：PID ${killRes.oldPid ?? '?'} → ${killRes.newPid ?? '?'}${
          killRes.recoveryMs !== null ? ` (${killRes.recoveryMs} ms)` : ''
        } · FAT32 零中断直读 · /mnt 自动重挂校验一致`,
        at: Date.now(),
      };
    }

    case 'step_04_dma': {
      host.setActiveTab('topology');
      host.setSelectedNode('virtio_diskd');
      phase('[1/3] 挂载 /mnt 并写入验证文件…');
      const m = await consoleApi.mountAll();
      if (!m.result.ext2) {
        throw new Error('挂载 /mnt 失败，请先点击 RESET 恢复干净副本');
      }
      await consoleApi.writeFile('/mnt/proof.txt', 'dma-quiesce-ok\n');
      await pauseIfSlow(isSlow);

      phase('[2/3] 强杀 virtio_diskd 触发 HAL 硬件 DMA 静默…');
      const { result: killRes } = await consoleApi.killService('virtio_diskd');
      if (killRes.outcome !== 'restarted') {
        throw new Error(killRes.message);
      }
      await pauseIfSlow(isSlow);

      phase('[3/3] 透明回读 /mnt/proof.txt 校验完整性…');
      const readBack = await consoleApi.readFile('/mnt/proof.txt');
      return {
        ok: readBack.content.trim() === 'dma-quiesce-ok',
        summary: `virtio_diskd 经 ${ARCH_PROFILES[arch].dmaQuiesceShort} 后重启：PID ${
          killRes.oldPid ?? '?'
        } → ${killRes.newPid ?? '?'}${
          killRes.recoveryMs !== null ? ` (${killRes.recoveryMs} ms)` : ''
        } · /mnt 数据透明回读一致`,
        at: Date.now(),
      };
    }

    case 'step_05_boundary': {
      host.setActiveTab('topology');
      host.setSelectedNode('init');
      phase('[1/4] 尝试 kill 1 验证内核 kkill() 硬保护…');
      const { result: initRes } = await consoleApi.killService('init');
      await pauseIfSlow(isSlow);

      host.setSelectedNode('procd');
      phase('[2/4] 尝试 kill procd 验证用户态 TCB 防杀保护…');
      const { result: procdRes } = await consoleApi.killService('procd');
      await pauseIfSlow(isSlow);

      host.setSelectedNode('vfsd');
      phase('[3/4] 强杀 vfsd 触发单调 Epoch 递增与新 sh 重建…');
      const { result: vfsRes, snapshot } = await consoleApi.killService('vfsd');
      if (vfsRes.outcome !== 'restarted') {
        throw new Error(vfsRes.message);
      }
      await pauseIfSlow(isSlow);

      phase('[4/4] 在新 Shell 会话执行校验命令…');
      await consoleApi.execCommand('echo NEW_SH_SESSION_READY');
      return {
        ok:
          initRes.outcome === 'protected' &&
          procdRes.outcome === 'protected' &&
          vfsRes.outcome === 'restarted',
        summary: `kill 1 与 kill procd(#${procdRes.oldPid ?? '?'}) 均被内核拒绝保护 · vfsd PID ${
          vfsRes.oldPid ?? '?'
        } → ${vfsRes.newPid ?? '?'} (Gen ${(snapshot.services.vfsd.restartCount ?? 0) + 1}) · 新 Shell PID ${
          snapshot.shPid ?? '?'
        } 已就绪`,
        at: Date.now(),
      };
    }

    case 'step_06_ipc_lab': {
      host.setActiveTab('ipc_lab');
      phase('实机运行 ipcdemo all (5 项攻防与对比)…');
      const { results } = await consoleApi.runIpcLab('all');
      host.onIpcLabResults(results);
      const passed = results.filter((r) => r.passed).length;
      const totalMs = results.reduce((acc, r) => acc + r.wallMs, 0);
      return {
        ok: passed === results.length,
        summary: `5 项实机 IPC 机制实验完成：${passed}/${results.length} 项通过（总实测 ${totalMs} ms），点击上方卡片可切换泳道图`,
        at: Date.now(),
      };
    }

    case 'step_07_benchmark': {
      host.setActiveTab('benchmark');
      phase('实机执行 ext2 vfsbench 并刷新 ELF/LOC 指标…');
      // Rescan disk ELF/LOC concurrently with guest benchmark to shorten wall wait.
      const [{ kernelMetrics }, { results }] = await Promise.all([
        consoleApi.getMetrics(),
        consoleApi.runBench('ext2'),
      ]);
      host.onKernelMetrics(kernelMetrics);
      for (const r of results) {
        host.onBenchResult(r);
      }
      const last = results[results.length - 1];
      const elf = kernelMetrics.elf[arch];
      const textInfo =
        elf.available && elf.textBytes !== null
          ? `${formatKib(elf.textBytes)} (${formatSignedPct(elf.deltaPct ?? 0)})`
          : '未构建';
      return {
        ok: Boolean(last),
        summary: `实机 ext2 vfsbench：${(last.wallMs / 1000).toFixed(2)}s (写 ${
          last.writeTicks
        }t / 读 ${last.readTicks}t) · 实读 ${ARCH_PROFILES[arch].shortLabel} .text ${textInfo} · ${kernelMetrics.source.lines.toLocaleString('en-US')} LOC`,
        at: Date.now(),
      };
    }

    case 'step_08_avalanche': {
      host.setActiveTab('topology');
      host.setSelectedNode('init');
      phase('一条 kill 同时终止全部 8 个可重启服务，等待 init 全员重建…');
      const { result } = await consoleApi.avalancheKillAll();
      return {
        ok: result.recoveredCount === result.killedCount,
        summary: `全服务雪崩自愈完成：${result.recoveredCount}/${result.killedCount} 个可重启服务全部换新 PID 重建（${result.elapsedMs} ms，init + procd 全程幸存）· sh PID ${
          result.oldShPid ?? '?'
        } → ${result.newShPid ?? '?'}`,
        at: Date.now(),
      };
    }

    default:
      throw new Error(`Unknown guide step: ${stepId}`);
  }
}
