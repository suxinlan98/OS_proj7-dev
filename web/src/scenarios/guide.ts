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

export type GuideTab = 'topology' | 'volumes' | 'benchmark' | 'ipc_lab';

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

function pauseIfSlow(isSlow: () => boolean): Promise<void> {
  if (!isSlow()) return Promise.resolve();
  return new Promise((resolve) => window.setTimeout(resolve, SLOW_PHASE_BEAT_MS));
}

export const GUIDE_STEPS: GuideStep[] = [
  {
    id: 'step_01_dag',
    index: 1,
    shortTitle: '9 服务 DAG 与防死锁',
    title: '9 服务用户态 DAG 隔离与 EIPC_TOPO 单向截断',
    badge: '架构边界',
    view: 'topology',
    focusNode: 'procd',
    spotlightTarget: 'topo-dag',
    spotlightLabel: '10 核心用户态进程 (init + 9 服务) 与 EIPC_TOPO 约束',
    diagramId: 'dag_topo',
    diagramCaption: '同步调用严格单向下行 (0→105→110→120→130→135)，同层/逆向在内核态即时截断；事件经 CAP_N 非阻塞上行',
    summary:
      '文件系统、外设驱动、进程管理（procd）、定时器（timerd）与 CPIO 引导装载均已迁出内核，形成 init + 9 服务严格无环 DAG；内核仅保留调度、COW、纯 IPC/kpool 与 proc_priv 特权门控。',
    keyPoints: [
      {
        label: 'FROZEN 预启动锁定',
        text: 'init 在 proc_create() 冻结窗内一次性锁定服务 Tier（procd 105 → vfsd 110 → FS/consoled 120 → drv 130 → timerd 135），内核强制校验 caller_tier >= recv_tier → EIPC_TOPO (-7)。',
      },
      {
        label: '用户态权威目录与零反链',
        text: 'consoled 对 vfsd 零反向能力，procd 仅凭 CAP_N 退出门铃通知 init；点击下方执行用户态 ps，通过 init(srvd) 与 procd(proclist) 实时列出全部 10 核心进程。',
      },
    ],
    actionLabel: '实机执行 ps 并观察分层逐跳 IPC 路径',
    actionHint: '执行 ps 聚合 init/procd 服务目录并触发分层逐跳 IPC 示意',
    requiresCleanServices: true,
    sourceTitle: () => 'EIPC_TOPO 单向拓扑截断核心源码',
    sources: () => [TOPO_SOURCE_LINK],
  },
  {
    id: 'step_02_volumes',
    index: 2,
    shortTitle: '64b 切片 Badge 隔离',
    title: '多文件系统共盘与 64 位 BLK_SLICE_BADGE 切片隔离',
    badge: '存储隔离',
    view: 'topology',
    focusNode: 'ext2d',
    spotlightTarget: 'topo-fs-tier',
    spotlightLabel: '三卷独立后端与 64 位逻辑磁盘切片 Badge',
    diagramId: 'badge_volumes',
    diagramCaption: '每次 blk_abi 请求附带内核不可伪造 64 位 (base, count) 切片 Badge，块驱动零文件系统耦合',
    summary:
      'xv6fs（/）、ext2（/mnt）与 FAT32（/fat，含 LFN）分别运行在独立地址空间并维护 128 块私有 LRU bcache，统一通过完全解耦 fs_param.h 的无缓存块驱动 virtio_diskd 访问底层磁盘。',
    keyPoints: [
      {
        label: '64 位逻辑切片身份',
        text: 'init 为各 FS 后端注入携带 BLK_SLICE_BADGE(base, count) 的 CAP_W；Badge 由内核在 IPC 转发阶段强制盖戳，virtio_diskd 直接按 (base, count) 硬裁剪扇区区间。',
      },
      {
        label: '跨卷联动验证',
        text: '实机挂载 /mnt 与 /fat，写入校验文件并跨卷复制至 /fat/copy.txt，可配合「0.3× 慢动作」清晰观察同步 IPC 逐跳接力与回传。',
      },
    ],
    actionLabel: '挂载三卷、写入校验文件并跨卷复制',
    actionHint: 'mount /mnt & /fat → 写 /mnt/proof.txt → 跨卷复制至 /fat/copy.txt',
    requiresCleanServices: true,
    sourceTitle: () => 'virtio_diskd 64 位逻辑切片隔离源码',
    sources: (arch) => SERVICE_CATALOG.virtio_diskd.sources(arch).slice(1),
  },
  {
    id: 'step_03_ext2',
    index: 3,
    shortTitle: '单卷故障自愈',
    title: '单文件系统崩溃隔离、自动重挂与脏位 fsck 自愈',
    badge: '故障隔离',
    view: 'topology',
    focusNode: 'ext2d',
    spotlightTarget: 'topo-ext2d',
    spotlightLabel: '实机故障注入目标：ext2d (/mnt)',
    diagramId: 'ext2_isolation',
    diagramCaption: '唯一 CAP_R 关闭即时收口故障，无关卷零中断；init 拉起新 PID 后自动重挂并经 s_state 自愈',
    summary:
      '在线强杀 ext2d 后，内核立即撤销其全局唯一 CAP_R 使上层快速获知 EIPC_DEAD，故障半径严格收敛在 /mnt 单卷，根卷与 FAT32 读写全程零中断。',
    keyPoints: [
      {
        label: '无关卷零中断',
        text: '强杀 ext2d 后立刻读取 /fat/copy.txt 验证独立进程与缓存隔离效果，随后再回读 /mnt/proof.txt 验证自动恢复闭环。',
      },
      {
        label: '原位重建与一致性修复',
        text: 'init 监测退出后原位拉起新 PID 的 ext2d 并通知 vfsd 重挂 /mnt，超级块 s_state 脏位自动触发 ext2_fsck 修复，原数据字节级一致。',
      },
    ],
    actionLabel: '实机强杀 ext2d，验证 FAT32 零中断与 /mnt 自愈',
    actionHint: 'kill ext2d → 读 /fat 零中断 → 回读 /mnt 校验字节一致',
    requiresCleanServices: true,
    sourceTitle: () => 'ext2d 自动重挂与恢复源码',
    sources: (arch) => SERVICE_CATALOG.ext2d.sources(arch),
  },
  {
    id: 'step_04_dma',
    index: 4,
    shortTitle: '硬件 DMA 静默',
    title: '无 IOMMU 下的双架构硬件 DMA 静默回读门禁',
    badge: '硬件安全',
    view: 'topology',
    focusNode: 'virtio_diskd',
    spotlightTarget: 'topo-dma-zone',
    spotlightLabel: 'Tier 130 块驱动与 HAL DMA 静默边界',
    diagramId: 'dma_quiesce',
    diagramCaption: 'kexit() 先经双架构 HAL 关停设备 DMA 并回读确认，再回收固定 pmem 页，杜绝悬空写内存',
    summary:
      '在无硬件 IOMMU 的虚拟平台上，用户态块驱动异常退出前必须先确认外设彻底停止 DMA，才能回收其固定物理页（pmem），否则在途写事务会破坏后续进程内存。',
    keyPoints: [
      {
        label: '双架构停机回读确认',
        text: 'RV64 写 VirtIO-MMIO Status=0 并经 io_fence() 回读确认；LA64 经内核静态 PCI ECAM 清除 PCI_COMMAND_MASTER 位并回读验证，失败则在 claimed_devs 中永久熔断该故障设备。',
      },
      {
        label: '三卷透明恢复',
        text: '资源安全回收后，init 原位重启 virtio_diskd 并经 PING 门控上线，上层三卷文件系统无需重启即可透明恢复块读写。',
      },
    ],
    actionLabel: '实机强杀 virtio_diskd，验证 DMA 静默与透明恢复',
    actionHint: 'kill virtio_diskd → HAL DMA 静默回收 → 回读 /mnt/proof.txt',
    requiresCleanServices: true,
    sourceTitle: (arch) => `hal.c (${ARCH_PROFILES[arch].shortLabel}) 硬件 DMA 静默与块驱动源码`,
    sources: (arch) => SERVICE_CATALOG.virtio_diskd.sources(arch),
  },
  {
    id: 'step_05_boundary',
    index: 5,
    shortTitle: 'TCB 防杀与跨代重建',
    title: 'init + procd 防杀 TCB 边界与 vfsd 单调 Epoch 重建',
    badge: '恢复边界',
    view: 'topology',
    focusNode: 'vfsd',
    spotlightTarget: 'topo-init-vfsd',
    spotlightLabel: 'init + procd 防杀用户态 TCB 与 vfsd 代次 Epoch 递增',
    diagramId: 'init_vfsd_boundary',
    diagramCaption: '内核 kkill() 显式拒绝终止 init 与 procd；vfsd 崩溃时递增 vfs_client_epoch 隔离旧会话并重启 sh',
    summary:
      '清晰区分不可杀控制面 TCB 与可重建业务中枢：PID 1 (init) 与持有 SYSCALL_MASK_PM 的 procd 受内核硬保护不可终止，而维护全局 FD 表的 vfsd 采用“Epoch 递增 + 孤儿回收 + 会话重建”的诚实恢复契约。',
    keyPoints: [
      {
        label: '双进程用户态 TCB 硬保护',
        text: '执行 kill 1 或 kill <procd> 时，内核 kkill() 判定 initproc 或 SYSCALL_MASK_PM 直接返回 -1，守住监管根与易失进程树。',
      },
      {
        label: '单调 Epoch 隔离旧状态',
        text: '强杀 vfsd 后旧 sh 退出并触发 procd 退出门铃通知 init；init 递增 vfs_client_epoch 冷装配新 vfsd，各 FS 后端回收旧孤儿块后拉起新 sh。',
      },
    ],
    actionLabel: '实机验证 init/procd 防杀，再强杀 vfsd 观察重建',
    actionHint: 'kill 1 & kill procd (拒绝) → kill vfsd → Epoch+1 重启 → 拉起新 sh',
    requiresCleanServices: true,
    sourceTitle: () => 'init/procd 防杀边界与 spawn_service_process 代次递增源码',
    sources: (arch) => [SERVICE_CATALOG.init.sources(arch)[1], SERVICE_CATALOG.vfsd.sources(arch)[3]],
  },
  {
    id: 'step_06_ipc_lab',
    index: 6,
    shortTitle: 'IPC 攻防与并发',
    title: 'IPC 权限边界实机攻防与 AsyncCall 并发管线',
    badge: '机制实证',
    view: 'ipc_lab',
    focusNode: 'kernel',
    spotlightTarget: 'ipc-lab-cards',
    spotlightLabel: '5 项零内核修改 /ipcdemo 实机实验',
    diagramId: 'ipc_lab_mechanisms',
    diagramCaption: '调用现有 syscall 实测 Badge 防伪造、EIPC_TOPO、Grant 越权拦截、AsyncCall 并发与 Pipe 对比',
    summary:
      '在零内核改动、零新增 syscall 前提下，通过独立用户态程序 /ipcdemo 实机运行 5 项机制验证，将真实内核返回码、客机 ticks 与宿主机 wallMs 呈现在卡片与泳道图中。',
    keyPoints: [
      {
        label: '三项隔离攻防',
        text: '实测伪造 Badge 遭内核覆写、逆向/同层同步调用返回 EIPC_TOPO (-7)、临时 Grant 越权写/越界读被拒及回复后自动撤销（EIPC_DEAD）。',
      },
      {
        label: '两项并发与延迟对比',
        text: '实测单线程 AsyncCall 并发管线（peak=6、乱序收割、服务崩溃 1:1 EIPC_DEAD）与同步串行差异，以及直连 IPC 与经 vfsd 转发 Pipe 的 2000 轮往返对比。',
      },
    ],
    actionLabel: '实机运行全部 5 项 IPC 机制实验',
    actionHint: '执行 ipcdemo all 并实时填充卡片、耗时柱与 PID 泳道图',
    requiresCleanServices: true,
    sourceTitle: () => 'ipcdemo.c 与内核 AsyncCall 源码',
    sources: () => IPC_LAB_CATALOG.async.sources,
  },
  {
    id: 'step_07_benchmark',
    index: 7,
    shortTitle: '实读体量与基准',
    title: '磁盘动态实读 ELF/LOC 与双架构性能对比',
    badge: '量化实证',
    view: 'benchmark',
    focusNode: 'kernel',
    spotlightTarget: 'tcb-live-grid',
    spotlightLabel: '实时解析磁盘 ELF .text/.symtab 与源码 LOC',
    diagramId: 'benchmark_tcb',
    diagramCaption: '零静态伪造数据：直接解析 build/*/kernel/kernel ELF64 与 src/kernel，并实测 vfsbench 叠加对比',
    summary:
      '顶部体量卡实时扫描当前仓库 src/kernel 源码行数并解析双架构内核 ELF64 .text 与 9 类禁用符号门禁（含 procd/CPIO/ipc_kcall）；结合 COW、本地核 IPC 直移交与独立 128b bcache，端到端吞吐领先宏内核基线 2.3×–5.5×。',
    keyPoints: [
      {
        label: '零过时静态数字',
        text: '服务端直接解析 ELF64 节表与 .symtab/.strtab，与 check_repo.py 9 项规则 1:1 对齐；重编内核后点「↻ 实读 ELF/LOC」立即同步。',
      },
      {
        label: '实机 vfsbench 叠加对照',
        text: '运行 ext2 顺序读写基准（3 × 256 KiB）后，本次实机壁钟耗时与 ticks 会以橙色标线直接叠加至与 c4efc2f 宏内核基线的对比条上。',
      },
    ],
    actionLabel: '运行实机 ext2 vfsbench 并刷新 ELF/LOC 实读',
    actionHint: '执行 vfsbench /mnt/b.tmp 3 256 并同步刷新磁盘 ELF 指标',
    requiresCleanServices: true,
    sourceTitle: () => 'AsyncCall 与双架构性能关键路径源码',
    sources: (arch) => [SERVICE_CATALOG.vfsd.sources(arch)[1], TOPO_SOURCE_LINK],
  },
  {
    id: 'step_08_avalanche',
    index: 8,
    shortTitle: '全员雪崩与熔断',
    title: '8 服务全员雪崩按层重建与 5 秒窗崩溃熔断',
    badge: '极限压测',
    view: 'topology',
    focusNode: 'init',
    spotlightTarget: 'topo-avalanche-zone',
    spotlightLabel: '8 个可重启服务全栈重建（init + procd 幸存）',
    diagramId: 'avalanche_fuse',
    diagramCaption: '一条 kill 同时终止全部 8 个可重启服务，init 依依赖拓扑由底向上异步探活拉起；连崩超限则单点熔断隔离',
    summary:
      '验证最极端故障场景：一条命令同时强杀全部 8 个可重启常驻服务（含 timerd），仅保留内核 TCB、PID 1 init 与 procd；同时支持单服务 5 秒窗连崩超 5 次自动熔断关闭端点。',
    keyPoints: [
      {
        label: '按依赖层异步探活全栈重建',
        text: 'init 经 timerd 0-tick 自愈后，按依赖拓扑依次恢复 Tier 130（uartd / virtio_diskd）→ Tier 120（3×FS / consoled）→ Tier 110（vfsd）并重建新 sh，全程不误累崩溃连击计数。',
      },
      {
        label: '自由验证入口',
        text: '完成导览后可点击任意 12 个节点进行单点 kill、5 秒连杀熔断实验、核对「能力与权限契约」与源码，或在右侧实时终端自由键入命令。',
      },
    ],
    actionLabel: '实机触发全服务雪崩自愈（一条命令杀全 8 可重启服务）',
    actionHint: '同时 kill 全部 8 个可重启服务 → 观察 init 全员换新 PID 重建',
    requiresCleanServices: true,
    sourceTitle: () => 'init.c 监管重建与崩溃熔断主循环源码',
    sources: (arch) => SERVICE_CATALOG.init.sources(arch),
  },
];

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
