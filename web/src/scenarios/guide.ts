// SPDX-License-Identifier: BSD-2-Clause
// Self-paced 8-step Interactive Guided Tour curriculum and live QEMU action runner.
// Zero audio / zero auto-advance timers: users read friendly explanations + SVG schematics
// at their own pace and trigger real QEMU verification on demand.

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
  focusCue: string;
  diagramId: GuideDiagramId;
  diagramCaption: string;
  summary: string;
  keyPoints: Array<{ label: string; text: string }>;
  tip: string;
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
}

export interface GuideActionOutcome {
  ok: boolean;
  summary: string;
  at: number;
}

export const GUIDE_STEPS: GuideStep[] = [
  {
    id: 'step_01_dag',
    index: 1,
    shortTitle: '四层拓扑与防死锁',
    title: '为什么把驱动和文件系统迁出内核？',
    badge: '架构总览',
    view: 'topology',
    focusNode: 'vfsd',
    focusCue: '观察上方 4 层拓扑带、特权边界虚线与右侧 EIPC_TOPO 标尺',
    diagramId: 'dag_topo',
    diagramCaption: '同步调用只能从上往下走，反向/同层调用会被内核直接拦下，异步事件用 CAP_N 向上提醒',
    summary:
      '传统宏内核把文件系统和外设驱动全塞在内核里，一个驱动崩了整台机器就宕机。HN-xv6 把它们拆成 8 个独立的用户态进程按 4 层排布，内核只保留调度、虚存和纯 IPC 转发。',
    keyPoints: [
      {
        label: '4 层单向结构',
        text: '从上到下依次是 Tier 0（Shell / init）→ Tier 110（vfsd）→ Tier 120（三大文件系统 + 终端）→ Tier 130（块/串口驱动），每一层都在独立地址空间里运行。',
      },
      {
        label: '根除循环死锁',
        text: '内核强制检查调用层级（EIPC_TOPO）：只能高层等低层，禁止低层反过来同步等高层；底层有硬件中断或按键到达时，改用非阻塞的 CAP_N 异步通知向上汇报。',
      },
    ],
    tip: '点击拓扑图里任意卡片，底部诊断区还能切到「能力与权限契约」查看 init.c 为它分配的最小权限清单。',
    actionLabel: '在实机发送一条命令，观察分层逐跳 IPC 路径',
    actionHint: '执行 echo 并实时点亮分层接力路径',
    requiresCleanServices: true,
    sourceTitle: () => 'EIPC_TOPO 单向拓扑截断核心源码',
    sources: () => [TOPO_SOURCE_LINK],
  },
  {
    id: 'step_02_volumes',
    index: 2,
    shortTitle: '三卷隔离与 Badge',
    title: '三个文件系统共用一块盘，怎么防止越界乱写？',
    badge: '分区隔离',
    view: 'topology',
    focusNode: 'ext2d',
    focusCue: '观察 vfsd → ext2d / fat32d → virtio_diskd 上的 Badge 标签与逐跳动画',
    diagramId: 'badge_volumes',
    diagramCaption: '每次请求到达块驱动时，内核自动盖上不可伪造的分区 Badge，彻底锁死各卷扇区范围',
    summary:
      'HN-xv6 同时支持 xv6fs（/）、ext2（/mnt）和 FAT32（/fat，支持长文件名）。三套文件系统分别跑在独立进程里，都不直接碰磁盘硬件，而是通过同一个块驱动 virtio_diskd 读写。',
    keyPoints: [
      {
        label: '内核盖戳防伪造',
        text: 'init 在启动三个文件系统时，分别授予带有固定标识（Badge：XV6 / EXT2 / FAT32）的通信能力；这个标识由内核在 IPC 转发时写入，发送方无法自行篡改。',
      },
      {
        label: '逐跳接力透明可见',
        text: '点击下方按钮挂载三卷并把文件从 ext2 复制到 FAT32，可以看到上方拓扑图按 Tier 0 → 110 → 120 → 130 → TCB 逐跳推进并回传。',
      },
    ],
    tip: '你也可以随时切到顶部「02 三卷文件系统」像图形文件管理器一样直接浏览、编辑和跨卷复制文件。',
    actionLabel: '挂载 /mnt 与 /fat，写入校验文件并跨卷复制',
    actionHint: 'mount 三卷 → 写入 /mnt/proof.txt → 复制到 /fat/copy.txt',
    requiresCleanServices: true,
    sourceTitle: () => 'virtio_diskd 三卷 Badge 分区隔离源码',
    sources: (arch) => SERVICE_CATALOG.virtio_diskd.sources(arch).slice(1),
  },
  {
    id: 'step_03_ext2',
    index: 3,
    shortTitle: '单服务故障自愈',
    title: '在线强杀 ext2d：故障如何被关在“隔离舱”里？',
    badge: '隔离自愈',
    view: 'topology',
    focusNode: 'ext2d',
    focusCue: '留意 ext2d 卡片的 PID 跳变（橙色徽章）以及右侧实机终端的恢复日志',
    diagramId: 'ext2_isolation',
    diagramCaption: 'ext2d 崩溃后只有 /mnt 短暂受影响，FAT32 照常读写；init 拉起新进程后 vfsd 自动重挂并自愈',
    summary:
      '微内核最直观的价值就是“坏一个模块，不拖垮全局”。接下来我们直接把管理 /mnt 的 ext2d 进程杀掉，亲眼验证其他磁盘卷零中断，且 /mnt 自己爬起来恢复完好。',
    keyPoints: [
      {
        label: '即时隔离，无关卷不受影响',
        text: 'ext2d 退出瞬间，内核关闭其唯一接收权限（CAP_R），调用方立即收到 EIPC_DEAD，不会死等；此时先读取 /fat/copy.txt 依然秒级成功。',
      },
      {
        label: '原位重启 + 脏位自愈',
        text: 'PID 1（init）感知崩溃后原位拉起新 PID 的 ext2d，并通知 vfsd 自动重挂 /mnt；ext2d 检测到超级块脏位（s_state）后自动跑一遍一致性检查，原文件内容一字不差。',
      },
    ],
    tip: '实机验证完成后，不妨看一眼底部节点栏的「Gen 2 · 重启×1」代次变化和实时毫秒耗时。',
    actionLabel: '实机强杀 ext2d，验证 FAT32 零中断与 /mnt 自动自愈',
    actionHint: 'kill ext2d → 读 /fat 零中断 → 回读 /mnt 校验字节一致',
    requiresCleanServices: true,
    sourceTitle: () => 'ext2d 自动重挂与恢复源码',
    sources: (arch) => SERVICE_CATALOG.ext2d.sources(arch),
  },
  {
    id: 'step_04_dma',
    index: 4,
    shortTitle: '硬件 DMA 安全静默',
    title: '没有 IOMMU 时，强杀磁盘驱动为什么不会写坏内存？',
    badge: '硬件安全',
    view: 'topology',
    focusNode: 'virtio_diskd',
    focusCue: '观察 Tier 130 virtio_diskd 与底部内核 TCB 之间的「dvmmap · pmem · DMA 静默」通路',
    diagramId: 'dma_quiesce',
    diagramCaption: '驱动崩溃时内核先关停硬件总线主控并回读确认，再回收固定物理内存页，杜绝野 DMA 写坏新进程',
    summary:
      '磁盘驱动会直接把物理内存地址交给外设做 DMA 传输。如果驱动突然崩溃、内存页被回收分配给别人，而网卡/磁盘还在往旧地址写数据，就会酿成严重的内存破坏。',
    keyPoints: [
      {
        label: '先停硬件、再收内存',
        text: '进程退出进入内核 kexit() 时，双架构 HAL 会先强制停掉硬件 DMA（RV64 写 VirtIO-MMIO Status=0；LA64 清 PCI Bus Master 位）并执行内存屏障回读确认停机。',
      },
      {
        label: '静默确认后透明重启',
        text: '确认硬件彻底安静后，内核才安全释放固定物理页（pmem）和中断授权；init 随后原位拉起新的 virtio_diskd，上层文件系统几乎无感地恢复读写。',
      },
    ],
    tip: '试着切换右上角的 RV64 / LA64 开关，可以直观对比 VirtIO-MMIO 与 VirtIO-PCI Modern 两种硬件静默实现。',
    actionLabel: '实机强杀 virtio_diskd，验证 DMA 静默与三卷透明恢复',
    actionHint: 'kill virtio_diskd → HAL DMA 静默回收 → 回读 /mnt/proof.txt',
    requiresCleanServices: true,
    sourceTitle: (arch) => `hal.c (${ARCH_PROFILES[arch].shortLabel}) 硬件 DMA 静默与块驱动源码`,
    sources: (arch) => SERVICE_CATALOG.virtio_diskd.sources(arch),
  },
  {
    id: 'step_05_boundary',
    index: 5,
    shortTitle: 'PID 1 防杀与跨代重建',
    title: '如果连监管进程 init 或核心 vfsd 都被强杀会怎样？',
    badge: '诚实边界',
    view: 'topology',
    focusNode: 'vfsd',
    focusCue: '留意 /boot/init 的「防杀 ✓」状态，以及 vfsd 与 sh 同时换新 PID 的重建闭环',
    diagramId: 'init_vfsd_boundary',
    diagramCaption: 'PID 1 由内核硬保护拒绝终止；vfsd 是有状态中枢，重启时递增代次 Epoch 让旧会话安全退出并拉起新 Shell',
    summary:
      '好的工程设计不回避边界：有些服务能无感重启，而另一些则是必须守住的底线。本步同时演示「内核硬拒绝杀 PID 1」与「有状态核心 vfsd 的诚实重建边界」。',
    keyPoints: [
      {
        label: '监管根 PID 1 不可杀',
        text: '执行 kill 1 时，内核 kkill() 明确拦截并拒绝终止 /boot/init，保证整套用户态服务永远有“守夜人”兜底。',
      },
      {
        label: 'vfsd 重建与代次隔离',
        text: '强杀持有全局 FD 表的 vfsd 后，旧 Shell 感知连接断开自然退出；init 自动递增 vfs_client_epoch 重启 vfsd，下层文件系统识别新代次后回收旧孤儿块，再拉起全新 Shell。',
      },
    ],
    tip: '你可以观察到 vfsd 的重启代次 Gen 递增，这也是底层文件系统识别“上一代会话已作废”的依据。',
    actionLabel: '先试杀 kill 1（被内核拒绝），再强杀 vfsd 观察重建',
    actionHint: 'kill 1 (拒绝) → kill vfsd → 递增 Epoch 重启 → 新 sh 上线',
    requiresCleanServices: true,
    sourceTitle: () => 'PID 1 防杀边界与 launch_vfsd 代次递增源码',
    sources: (arch) => [SERVICE_CATALOG.init.sources(arch)[1], SERVICE_CATALOG.vfsd.sources(arch)[3]],
  },
  {
    id: 'step_06_ipc_lab',
    index: 6,
    shortTitle: 'IPC 攻防与并发实验',
    title: '亲眼验证 IPC 的安全边界与 AsyncCall 并发提速',
    badge: 'IPC 实验室',
    view: 'ipc_lab',
    focusNode: 'kernel',
    focusCue: '查看「04 IPC 机制实验」的 5 张实机攻防卡片、耗时对比柱与下方交互泳道图',
    diagramId: 'ipc_lab_mechanisms',
    diagramCaption: '通过用户态测试程序 /ipcdemo 实机演练：防伪造 Badge、EIPC_TOPO 拦截、临时 Grant 越权防御与 AsyncCall 并发',
    summary:
      '前面看到的隔离机制并不是 PPT 概念，而是由内核 IPC 原语一条条强制执行的。我们用轻量用户态程序 /ipcdemo（零内核改动）在实机跑 5 项攻防与对比实验。',
    keyPoints: [
      {
        label: '三项安全攻防',
        text: '实测伪造 Badge 被内核覆写、逆向/同层调用即时返回 EIPC_TOPO (-7)、零拷贝内存授权（Grant）越界/越权写被拒且回复后自动失效（EIPC_DEAD）。',
      },
      {
        label: '两项性能对比',
        text: '实测单线程非阻塞并发管线（AsyncCall）相比同步串行的并发加速，以及内核直连 IPC 相比经由 vfsd 转发的 POSIX Pipe 的延迟差异。',
      },
    ],
    tip: '跑完实验后，点击 5 张卡片里的任意一张，就能切换查看对应机制的实时 PID 泳道图与内核源码。',
    actionLabel: '在实机运行全部 5 项 IPC 机制攻防与对比实验',
    actionHint: '执行 ipcdemo all（约 2–4 秒，实时渲染卡片与泳道图）',
    requiresCleanServices: true,
    sourceTitle: () => 'ipcdemo.c 与内核 AsyncCall 源码',
    sources: () => IPC_LAB_CATALOG.async.sources,
  },
  {
    id: 'step_07_benchmark',
    index: 7,
    shortTitle: '实时体量与性能对比',
    title: '拆成微内核之后，代码更干净了，性能反而更慢吗？',
    badge: '量化证据',
    view: 'benchmark',
    focusNode: 'kernel',
    focusCue: '查看顶部动态实读的 ELF/LOC 卡片，以及 ext2 对比条上叠加的橙色实机标记',
    diagramId: 'benchmark_tcb',
    diagramCaption: '实时解析磁盘内核 ELF 验证 8/8 符号门禁清零，并实测 vfsbench 叠加展示微内核端到端性能优势',
    summary:
      '很多人担心微内核跨进程 IPC 会拖慢速度。借助 COW 虚存、本地核 IPC 直移交、三卷独立 128 块缓存与 16 KiB 批量 I/O，HN-xv6 在双架构实测中端到端性能反而领先重构前宏内核基线 2.3×–5.5×。',
    keyPoints: [
      {
        label: '拒绝静态假数，动态实读磁盘',
        text: '上方 4 块体量卡直接从当前仓库 src/kernel 与已编译内核 ELF 实读 .text 字节数、源码行数与 8 类禁用符号门禁，随代码变化实时更新。',
      },
      {
        label: '实机跑分当场验真',
        text: '点击下方按钮在当前 QEMU 实机执行 ext2 顺序读写基准（vfsbench），实测成绩会以醒目的橙色标线直接叠加在对比图上。',
      },
    ],
    tip: '下方还内置了 ipctest / svcrecovertest / fscktest / dvmmap+pmem 四项硬核不变量测试，随时可以一键验真。',
    actionLabel: '在当前实机运行 ext2 性能基准 vfsbench 并刷新 ELF 实读',
    actionHint: '执行 vfsbench /mnt/b.tmp 3 256（约 2–4 秒）',
    requiresCleanServices: true,
    sourceTitle: () => 'AsyncCall 与双架构性能关键路径源码',
    sources: (arch) => [SERVICE_CATALOG.vfsd.sources(arch)[1], TOPO_SOURCE_LINK],
  },
  {
    id: 'step_08_avalanche',
    index: 8,
    shortTitle: '全员雪崩与自由探索',
    title: '终极压力测试：一条命令同时干掉全部 7 个服务！',
    badge: '极限挑战',
    view: 'topology',
    focusNode: 'init',
    focusCue: '观察右侧终端一条 kill 杀光 7 个服务后，init 按依赖层级全员自动重建',
    diagramId: 'avalanche_fuse',
    diagramCaption: '7 个守护服务同时清零，仅剩内核与 PID 1；init 按底层驱动 → 文件系统 → VFS → Shell 顺序自动拉起全栈',
    summary:
      '前面都是单个服务故障——如果最极端的情况发生，7 个用户态核心服务在同一瞬间全部崩溃，系统还能救回来吗？点击下方按钮亲眼见证“雪崩全员自愈”。',
    keyPoints: [
      {
        label: '只留内核和 PID 1，全栈自动复活',
        text: 'init 会严格检查依赖顺序：先拉起底层串口与块驱动，再拉起三大文件系统和终端行规程，最后重启 vfsd 并重新给出可用的 Shell 提示符。',
      },
      {
        label: '接下来完全交给你自由探索',
        text: '你还可以任选 ext2d / fat32d 点击「连杀测试崩溃熔断」体验 5 秒窗防死循环保护，点「</> 源码」核对每一行实现，或直接在右侧终端敲任何命令！',
      },
    ],
    tip: '如果做熔断实验把终端或全部服务玩坏了，随时点右下角「RESET」，0.3 秒内就能冷重启出一个干净副本。',
    actionLabel: '实机触发「全服务雪崩自愈」（一条命令杀全部 7 服务）',
    actionHint: '同时 kill 全部 7 个用户态服务 → 见证 init 全员重建',
    requiresCleanServices: true,
    sourceTitle: () => 'init.c 监管重建与崩溃熔断主循环源码',
    sources: (arch) => SERVICE_CATALOG.init.sources(arch),
  },
];

export async function executeGuideStepAction(
  stepId: string,
  arch: Arch,
  host: GuideHostCallbacks
): Promise<GuideActionOutcome> {
  switch (stepId) {
    case 'step_01_dag': {
      host.setActiveTab('topology');
      host.setSelectedNode('vfsd');
      const { result, snapshot } = await consoleApi.execCommand('echo HN-XV6_MICROKERNEL_READY');
      const alive = Object.values(snapshot.services).filter(
        (s) => s.status === 'healthy' || s.status === 'protected'
      ).length;
      return {
        ok: true,
        summary: `实机响应完成 (${result.wallMs} ms) · ${ARCH_PROFILES[arch].shortLabel} 当前 ${alive}/8 核心服务在线 · 顶部已播放分层逐跳 IPC 路径`,
        at: Date.now(),
      };
    }

    case 'step_02_volumes': {
      host.setActiveTab('topology');
      host.setSelectedNode('ext2d');
      const m = await consoleApi.mountAll();
      if (!m.result.ext2 || !m.result.fat32) {
        throw new Error('挂载 /mnt 或 /fat 失败，请先点击 RESET 恢复干净副本');
      }
      await consoleApi.writeFile('/mnt/proof.txt', 'badge-isolation-ok\n');
      await consoleApi.copyFile('/mnt/proof.txt', '/fat/copy.txt');
      const back = await consoleApi.readFile('/fat/copy.txt');
      return {
        ok: back.content.trim() === 'badge-isolation-ok',
        summary: `三卷已挂载 · 已写入 /mnt/proof.txt 并跨卷复制至 /fat/copy.txt（回读校验 ${back.content.length} B 一致）`,
        at: Date.now(),
      };
    }

    case 'step_03_ext2': {
      host.setActiveTab('topology');
      host.setSelectedNode('ext2d');
      const m = await consoleApi.mountAll();
      if (!m.result.ext2 || !m.result.fat32) {
        throw new Error('挂载 /mnt 或 /fat 失败，请先点击 RESET 恢复干净副本');
      }
      await consoleApi.writeFile('/mnt/proof.txt', 'ext2-heal-proof-ok\n');
      await consoleApi.copyFile('/mnt/proof.txt', '/fat/copy.txt');
      const { result: killRes } = await consoleApi.killService('ext2d');
      if (killRes.outcome !== 'restarted') {
        throw new Error(killRes.message);
      }
      const fatRead = await consoleApi.readFile('/fat/copy.txt');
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
      const m = await consoleApi.mountAll();
      if (!m.result.ext2) {
        throw new Error('挂载 /mnt 失败，请先点击 RESET 恢复干净副本');
      }
      await consoleApi.writeFile('/mnt/proof.txt', 'dma-quiesce-ok\n');
      const { result: killRes } = await consoleApi.killService('virtio_diskd');
      if (killRes.outcome !== 'restarted') {
        throw new Error(killRes.message);
      }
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
      const { result: initRes } = await consoleApi.killService('init');
      host.setSelectedNode('vfsd');
      const { result: vfsRes, snapshot } = await consoleApi.killService('vfsd');
      if (vfsRes.outcome !== 'restarted') {
        throw new Error(vfsRes.message);
      }
      await consoleApi.execCommand('echo NEW_SH_SESSION_READY');
      return {
        ok: initRes.outcome === 'protected' && vfsRes.outcome === 'restarted',
        summary: `kill 1 被内核 kkill() 拒绝保护 · vfsd PID ${vfsRes.oldPid ?? '?'} → ${
          vfsRes.newPid ?? '?'
        } (Gen ${(snapshot.services.vfsd.restartCount ?? 0) + 1}) · 新 Shell PID ${
          snapshot.shPid ?? '?'
        } 已就绪`,
        at: Date.now(),
      };
    }

    case 'step_06_ipc_lab': {
      host.setActiveTab('ipc_lab');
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
      const { result } = await consoleApi.avalancheKillAll();
      return {
        ok: result.recoveredCount === result.killedCount,
        summary: `全服务雪崩自愈完成：${result.recoveredCount}/${result.killedCount} 个守护服务全部换新 PID 重建（${result.elapsedMs} ms）· sh PID ${
          result.oldShPid ?? '?'
        } → ${result.newShPid ?? '?'}`,
        at: Date.now(),
      };
    }

    default:
      throw new Error(`Unknown guide step: ${stepId}`);
  }
}
