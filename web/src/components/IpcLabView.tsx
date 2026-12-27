// SPDX-License-Identifier: BSD-2-Clause
// View 04: Live User-Space IPC Mechanism Attack/Defense & Comparison Lab.
// Runs /ipcdemo via existing syscalls (zero kernel modifications) and visualizes
// real return codes, guest ticks, host wall-clock ms, and interactive SVG swimlanes.

import { useState } from 'react';
import {
  ARCH_PROFILES,
  IPC_LAB_CATALOG,
  IPC_LAB_ORDER,
  type SourceLink,
} from '../../shared/catalog';
import type {
  Arch,
  IpcLabActor,
  IpcLabCaseId,
  IpcLabCaseResult,
  IpcLabCheck,
  SessionSnapshot,
} from '../../shared/protocol';

interface IpcLabViewProps {
  arch: Arch;
  snapshot: SessionSnapshot | null;
  results: Partial<Record<`${Arch}:${IpcLabCaseId}`, IpcLabCaseResult>>;
  runningTarget: IpcLabCaseId | 'all' | null;
  onRunTarget: (target: IpcLabCaseId | 'all') => Promise<void>;
  onReset: () => void;
  onOpenSources: (title: string, links: SourceLink[]) => void;
}

const EIPC_NAMES: Record<number, string> = {
  0: 'EIPC_OK',
  [-1]: 'EIPC_INVAL',
  [-2]: 'EIPC_DEAD',
  [-3]: 'EIPC_INTR',
  [-4]: 'EIPC_PERM',
  [-5]: 'EIPC_NOSPACE',
  [-6]: 'EIPC_BUSY',
  [-7]: 'EIPC_TOPO',
  [-8]: 'EIPC_NOENT',
};

// Tier/fork-config guards return raw -1 rather than an EIPC_* code.
function fmtRc(rc: number, op?: string): string {
  if (
    op &&
    (op.startsWith('proc_set_tier') || op.startsWith('proc_fork_cfg')) &&
    rc === -1
  ) {
    return '-1 (DENIED)';
  }
  const name = EIPC_NAMES[rc];
  return name ? `${name} (${rc})` : String(rc);
}

interface SwimlaneStep {
  from: 0 | 1 | 2;
  to: 0 | 1 | 2;
  label: string;
  badge: string;
  tone: 'ok' | 'blocked' | 'notify' | 'reply';
}

interface SwimlaneSpec {
  lanes: [
    { title: string; sub: string },
    { title: string; sub: string },
    { title: string; sub: string },
  ];
  steps: SwimlaneStep[];
}

function findActor(actors: IpcLabActor[] | undefined, role: string): IpcLabActor | undefined {
  return actors?.find((a) => a.role === role);
}

function findCheck(checks: IpcLabCheck[] | undefined, id: string): IpcLabCheck | undefined {
  return checks?.find((c) => c.id === id);
}

function buildSwimlaneSpec(
  caseId: IpcLabCaseId,
  result: IpcLabCaseResult | undefined
): SwimlaneSpec {
  const actors = result?.actors;
  const checks = result?.checks;

  switch (caseId) {
    case 'badge': {
      const broker = findActor(actors, 'broker');
      const client = findActor(actors, 'client');
      const server = findActor(actors, 'server');
      const c1 = findCheck(checks, 'factory_deny');
      const c2 = findCheck(checks, 'single_cap_r');
      const c3 = findCheck(checks, 'badge_forge_mint');
      const c4 = findCheck(checks, 'clofork_strip');
      const c6 = findCheck(checks, 'kernel_badge_stamp');
      const stamped = c6?.detail.match(/stamped=(0x[0-9A-Fa-f]+)/)?.[1] ?? '0xCAFE1234';
      return {
        lanes: [
          {
            title: 'Broker / Client',
            sub: broker && client ? `PID #${broker.pid} / #${client.pid}` : '发起方 / 攻击者',
          },
          {
            title: 'Kernel IPC 门禁',
            sub: '能力表 · Badge 盖戳',
          },
          {
            title: 'Server (CAP_R)',
            sub: server ? `PID #${server.pid} · 唯一接收` : '接收服务端',
          },
        ],
        steps: [
          {
            from: 0,
            to: 1,
            label: '工厂句柄 ipc_recv(master)',
            badge: c1 ? `✕ ${fmtRc(c1.rc)}` : '✕ EIPC_PERM (-4)',
            tone: 'blocked',
          },
          {
            from: 0,
            to: 1,
            label: '重复铸造第二枚 CAP_R',
            badge: c2 ? `✕ ${fmtRc(c2.rc)}` : '✕ EIPC_BUSY (-6)',
            tone: 'blocked',
          },
          {
            from: 0,
            to: 1,
            label: 'scoped 篡改 Badge 0x9999',
            badge: c3 ? `✕ ${fmtRc(c3.rc)}` : '✕ EIPC_PERM (-4)',
            tone: 'blocked',
          },
          {
            from: 0,
            to: 1,
            label: 'fork() 后访问主控 (CLOFORK)',
            badge: c4 ? `✕ ${fmtRc(c4.rc)}` : '✕ EIPC_INVAL (-1)',
            tone: 'blocked',
          },
          {
            from: 0,
            to: 2,
            label: '伪造 req.badge=0xDEADBEEF 发起 ipc_call',
            badge: `内核覆写 → ${stamped}`,
            tone: 'ok',
          },
          {
            from: 2,
            to: 0,
            label: 'Server 回显内核实盖 Badge + sender_pid',
            badge: c6 ? `${fmtRc(c6.rc)} · PID #${client?.pid ?? '?'}` : 'EIPC_OK (0)',
            tone: 'reply',
          },
        ],
      };
    }

    case 'topo': {
      const cli = findActor(actors, 'client');
      const mid = findActor(actors, 'mid');
      const sib = findActor(actors, 'sib');
      const leaf = findActor(actors, 'leaf');
      const c1 = findCheck(checks, 'svc_tier_deny');
      const c2 = findCheck(checks, 'tier_monotonic_deny');
      const c3 = findCheck(checks, 'down_call');
      const c4 = findCheck(checks, 'up_call_topo');
      const c5 = findCheck(checks, 'lateral_self_topo');
      const c6 = findCheck(checks, 'up_notify_cap_n');
      return {
        lanes: [
          {
            title: 'Client(0) / Mid(20)',
            sub: cli && mid ? `PID #${cli.pid} / #${mid.pid}` : '上层 / 中间层',
          },
          {
            title: 'Kernel EIPC_TOPO',
            sub: 'FROZEN 升层 · 单向截断',
          },
          {
            title: 'Leaf(30) / Sib(20)',
            sub: leaf && sib ? `PID #${leaf.pid} / #${sib.pid}` : '底层 / 同层节点',
          },
        ],
        steps: [
          {
            from: 0,
            to: 1,
            label: '越权申请服务层 & 降层装配 (20→15)',
            badge:
              c1 && c2
                ? `✕ rc=${c1.rc} / ${c2.rc} (限单调升层)`
                : '✕ -1 (DENIED)',
            tone: 'blocked',
          },
          {
            from: 0,
            to: 1,
            label: '同层(20→20) & 自呼截断',
            badge: c5 ? `✕ ${fmtRc(c5.rc)}` : '✕ EIPC_TOPO (-7)',
            tone: 'blocked',
          },
          {
            from: 0,
            to: 2,
            label: '合法单向下行 ipc_call (Tier 20 → 30)',
            badge: c3 ? fmtRc(c3.rc) : 'EIPC_OK (0)',
            tone: 'ok',
          },
          {
            from: 2,
            to: 1,
            label: '逆向上呼 Leaf(30) → Mid(20)',
            badge: c4 ? `✕ ${fmtRc(c4.rc)}` : '✕ EIPC_TOPO (-7)',
            tone: 'blocked',
          },
          {
            from: 2,
            to: 0,
            label: '合法上行非阻塞异步通知 CAP_N (0xA5)',
            badge: c6 ? `${fmtRc(c6.rc)} · bits=0xA5` : 'EIPC_OK · CAP_N',
            tone: 'notify',
          },
        ],
      };
    }

    case 'grant': {
      const client = findActor(actors, 'client');
      const server = findActor(actors, 'server');
      const c1 = findCheck(checks, 'grant_read_ro');
      const c2 = findCheck(checks, 'grant_write_ro_deny');
      const c3 = findCheck(checks, 'grant_oob_deny');
      const c4 = findCheck(checks, 'grant_read_wo_deny');
      const c5 = findCheck(checks, 'grant_write_wo_ok');
      const c6 = findCheck(checks, 'grant_post_reply_revoke');
      return {
        lanes: [
          {
            title: 'Client (调用方)',
            sub: client ? `PID #${client.pid} · R/W 64B` : '授予临时只读/只写窗',
          },
          {
            title: 'Kernel Grant 表',
            sub: '隐藏 VA · 边界/方向校验',
          },
          {
            title: 'Server (服务方)',
            sub: server ? `PID #${server.pid} · 仅见 len/flags` : '跨空间拷贝与攻击',
          },
        ],
        steps: [
          {
            from: 0,
            to: 2,
            label: 'ipc_call_grant(slot0:R 64B, slot1:W 64B)',
            badge: 'VA 已隐藏 · 仅透传长度',
            tone: 'ok',
          },
          {
            from: 2,
            to: 0,
            label: '合法读只读窗 ipc_grant_read(slot0, 64B)',
            badge: c1 ? fmtRc(c1.rc) : 'EIPC_OK (0)',
            tone: 'ok',
          },
          {
            from: 2,
            to: 1,
            label: '写只读窗 slot0 / 读只写窗 slot1',
            badge:
              c2 && c4
                ? `✕ ${fmtRc(c2.rc)} / ${c4.rc}`
                : '✕ EIPC_PERM (-4)',
            tone: 'blocked',
          },
          {
            from: 2,
            to: 1,
            label: '越界拷贝攻击 (len=128 > 64)',
            badge: c3 ? `✕ ${fmtRc(c3.rc)}` : '✕ EIPC_INVAL (-1)',
            tone: 'blocked',
          },
          {
            from: 2,
            to: 0,
            label: '合法写回 slot1:W 并 ipc_reply 结束调用',
            badge: c5 ? `${fmtRc(c5.rc)} · 校验一致` : 'EIPC_OK (0)',
            tone: 'reply',
          },
          {
            from: 2,
            to: 1,
            label: '回复后重用 rcvid 读已撤销 Grant',
            badge: c6 ? `✕ ${fmtRc(c6.rc)}` : '✕ EIPC_DEAD (-2)',
            tone: 'blocked',
          },
        ],
      };
    }

    case 'async': {
      const client = findActor(actors, 'client');
      const worker = findActor(actors, 'worker');
      const mSync = result?.metrics.find((m) => m.key === 'sync_serial');
      const mAsync = result?.metrics.find((m) => m.key === 'async_pipeline');
      const cCrash = findCheck(checks, 'async_crash_dead');
      return {
        lanes: [
          {
            title: 'Client (调用方)',
            sub: client ? `PID #${client.pid} · 6 笔负载` : '串行 vs 并发提交',
          },
          {
            title: 'Kernel AsyncPool',
            sub: '动态 kpool · IPC_TAG_ASYNC',
          },
          {
            title: 'Worker Service',
            sub: worker ? `PID #${worker.pid} · timerd(1t)` : '慢 I/O 模拟服务',
          },
        ],
        steps: [
          {
            from: 0,
            to: 2,
            label: '对照组：同步 ipc_call 串行 6 轮（每笔阻塞 1t）',
            badge: mSync ? `${mSync.wallMs} ms · ${mSync.ticks}t` : '~6 ticks 串行',
            tone: 'ok',
          },
          {
            from: 0,
            to: 1,
            label: '非阻塞压入 6 笔 ipc_acall',
            badge: `peak=${mAsync?.extra?.peak ?? '6'} 并发零阻塞`,
            tone: 'ok',
          },
          {
            from: 1,
            to: 2,
            label: '收齐 6 笔共享 1 次 timerd pause(1)',
            badge: '消除队头阻塞',
            tone: 'ok',
          },
          {
            from: 2,
            to: 0,
            label: '逆序回包 → IPC_TAG_ASYNC + ipc_areap 收割',
            badge: mAsync
              ? `${mAsync.wallMs} ms · ${mAsync.ticks}t · [${mAsync.extra?.order ?? '5..0'}]`
              : '~1t · 乱序 [5,4,3,2,1,0]',
            tone: 'notify',
          },
          {
            from: 2,
            to: 1,
            label: '3 笔在途时 Worker 崩溃退出',
            badge: cCrash ? `✕ EIPC_DEAD · ${cCrash.detail}` : '✕ EIPC_DEAD (3/3)',
            tone: 'blocked',
          },
        ],
      };
    }

    case 'bench': {
      const client = findActor(actors, 'client');
      const ipcSrv = findActor(actors, 'ipc_srv');
      const pipePeer = findActor(actors, 'pipe_peer');
      const mIpc = result?.metrics.find((m) => m.key === 'ipc_direct');
      const mPipe = result?.metrics.find((m) => m.key === 'vfs_pipe');
      return {
        lanes: [
          {
            title: 'Client (基准发起)',
            sub: client ? `PID #${client.pid} · 2000 轮` : '2000 轮 96B/40B',
          },
          {
            title: 'Kernel IPC vs vfsd',
            sub: '直移交 vs VFS 管道转发',
          },
          {
            title: 'Peer Server',
            sub:
              ipcSrv && pipePeer
                ? `IPC #${ipcSrv.pid} · Pipe #${pipePeer.pid}`
                : '对端应答进程',
          },
        ],
        steps: [
          {
            from: 0,
            to: 2,
            label: '路径 A：ipc_call + ipc_reply_recv × 2000 轮',
            badge: mIpc ? `${mIpc.wallMs} ms · ${mIpc.ticks}t` : '纯内核直移交',
            tone: 'ok',
          },
          {
            from: 2,
            to: 0,
            label: '零 VFS 跳转、零 kalloc、合并回复接收单次陷入',
            badge: '96B req / 40B resp',
            tone: 'reply',
          },
          {
            from: 0,
            to: 1,
            label: '路径 B：POSIX pipe write/read → 经由 vfsd 转发',
            badge: '用户态 VFS 多跳拷贝',
            tone: 'ok',
          },
          {
            from: 1,
            to: 2,
            label: 'vfsd 管道缓冲唤醒对端并经 vfsd 返回 × 2000 轮',
            badge: mPipe ? `${mPipe.wallMs} ms · ${mPipe.ticks}t` : '经 vfsd 往返',
            tone: 'reply',
          },
        ],
      };
    }
  }
}

// ---- 3-Lifeline Swimlane Renderer ----
// Widen advance estimate for CJK chars so pills stay centered inside the 560px viewBox.
function measureSvgBadgeWidth(text: string): number {
  let w = 0;
  for (const ch of text) {
    w += ch.charCodeAt(0) > 0xff ? 10.4 : 6.2;
  }
  return Math.min(256, Math.max(96, Math.ceil(w) + 22));
}

function IpcSwimlaneSvg({
  caseId,
  result,
}: {
  caseId: IpcLabCaseId;
  result: IpcLabCaseResult | undefined;
}) {
  const spec = buildSwimlaneSpec(caseId, result);
  const laneX: [number, number, number] = [86, 280, 474];
  const rowStart = 84;
  const rowStep = 52;
  // Dynamic viewBox height scales to 4-, 5-, and 6-step scenarios.
  const svgHeight = rowStart + spec.steps.length * rowStep + 14;

  const toneColor = (tone: SwimlaneStep['tone']) => {
    switch (tone) {
      case 'blocked':
        return '#DC2626';
      case 'notify':
        return '#15803D';
      case 'reply':
        return '#0F766E';
      case 'ok':
        return '#1A1A18';
    }
  };

  const pillColors = (tone: SwimlaneStep['tone']) => {
    switch (tone) {
      case 'blocked':
        return { fill: '#FEF2F2', stroke: '#FCA5A5', text: '#B91C1C' };
      case 'notify':
        return { fill: '#ECFDF3', stroke: '#86EFAC', text: '#15803D' };
      case 'reply':
        return { fill: '#F0FDFA', stroke: '#5EEAD4', text: '#0F766E' };
      case 'ok':
        return { fill: '#FFF3EB', stroke: '#F3A67C', text: '#C2410C' };
    }
  };

  return (
    <svg
      className="swimlane-svg"
      viewBox={`0 0 560 ${svgHeight}`}
      preserveAspectRatio="xMidYMin meet"
      role="img"
      aria-label={`${IPC_LAB_CATALOG[caseId].title} 实机交互泳道图`}
    >
      <defs>
        <marker
          id="sl-arrow-ink"
          viewBox="0 0 10 10"
          refX="8.5"
          refY="5"
          markerWidth="6"
          markerHeight="6"
          orient="auto"
        >
          <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#1A1A18" />
        </marker>
        <marker
          id="sl-arrow-red"
          viewBox="0 0 10 10"
          refX="8.5"
          refY="5"
          markerWidth="6"
          markerHeight="6"
          orient="auto"
        >
          <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#DC2626" />
        </marker>
        <marker
          id="sl-arrow-green"
          viewBox="0 0 10 10"
          refX="8.5"
          refY="5"
          markerWidth="6"
          markerHeight="6"
          orient="auto"
        >
          <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#15803D" />
        </marker>
        <marker
          id="sl-arrow-teal"
          viewBox="0 0 10 10"
          refX="8.5"
          refY="5"
          markerWidth="6"
          markerHeight="6"
          orient="auto"
        >
          <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#0F766E" />
        </marker>
      </defs>

      {/* 3 Vertical Lifelines */}
      {spec.lanes.map((lane, idx) => {
        const cx = laneX[idx];
        const isKernel = idx === 1;
        return (
          <g key={lane.title}>
            <line
              x1={cx}
              y1={52}
              x2={cx}
              y2={svgHeight - 10}
              stroke={isKernel ? '#EA580C' : '#C8C6BC'}
              strokeWidth={isKernel ? 1.5 : 1.2}
              strokeDasharray="4 4"
            />
            <rect
              x={cx - 80}
              y={8}
              width={160}
              height={42}
              rx={7}
              fill={isKernel ? '#1A1A18' : '#FFFFFF'}
              stroke={isKernel ? '#1A1A18' : '#D4D2C9'}
              strokeWidth={1.1}
            />
            <text
              x={cx}
              y={25}
              textAnchor="middle"
              fontSize={11.5}
              fontWeight={700}
              fill={isKernel ? '#F7F6F2' : '#1A1A18'}
            >
              {lane.title}
            </text>
            <text
              x={cx}
              y={41}
              textAnchor="middle"
              fontFamily="var(--font-mono)"
              fontSize={9.5}
              fill={isKernel ? '#FDBA74' : '#6E6C64'}
            >
              {lane.sub}
            </text>
          </g>
        );
      })}

      {/* Ordered Interaction Rows */}
      {spec.steps.map((st, idx) => {
        const y = rowStart + idx * rowStep;
        const x1 = laneX[st.from];
        const x2 = laneX[st.to];
        const midX = (x1 + x2) / 2;
        const color = toneColor(st.tone);
        const marker =
          st.tone === 'blocked'
            ? 'url(#sl-arrow-red)'
            : st.tone === 'notify'
              ? 'url(#sl-arrow-green)'
              : st.tone === 'reply'
                ? 'url(#sl-arrow-teal)'
                : 'url(#sl-arrow-ink)';
        const pCol = pillColors(st.tone);
        const badgeW = measureSvgBadgeWidth(st.badge);

        return (
          <g key={`${idx}-${st.label}`}>
            {/* Subtle row band */}
            <rect
              x={6}
              y={y - 22}
              width={548}
              height={42}
              rx={6}
              fill={idx % 2 === 0 ? '#FAF9F6' : 'transparent'}
            />
            {/* Step index */}
            <circle cx={20} cy={y} r={8.5} fill="#EFECE4" stroke="#D4D2C9" />
            <text
              x={20}
              y={y + 3.5}
              textAnchor="middle"
              fontFamily="var(--font-mono)"
              fontSize={9.5}
              fontWeight={700}
              fill="#585751"
            >
              {idx + 1}
            </text>

            {/* Action label above arrow */}
            <text
              x={midX}
              y={y - 8}
              textAnchor="middle"
              fontSize={10.5}
              fontWeight={600}
              fill="#2B2A26"
            >
              {st.label}
            </text>

            {/* Arrow line */}
            <line
              x1={x1}
              y1={y + 1}
              x2={x2}
              y2={y + 1}
              stroke={color}
              strokeWidth={st.tone === 'blocked' ? 2 : 1.7}
              strokeDasharray={
                st.tone === 'notify' || st.tone === 'reply' ? '5 3' : undefined
              }
              markerEnd={marker}
            />

            {/* Blocked truncation X mark at Kernel boundary */}
            {st.tone === 'blocked' && (
              <g>
                <circle
                  cx={x2}
                  cy={y + 1}
                  r={6.5}
                  fill="#DC2626"
                  stroke="#FFFFFF"
                  strokeWidth={1.2}
                />
                <text
                  x={x2}
                  y={y + 4}
                  textAnchor="middle"
                  fontSize={9}
                  fontWeight={800}
                  fill="#FFFFFF"
                >
                  ✕
                </text>
              </g>
            )}

            {/* Result badge below arrow */}
            <rect
              x={midX - badgeW / 2}
              y={y + 10}
              width={badgeW}
              height={16}
              rx={8}
              fill={pCol.fill}
              stroke={pCol.stroke}
              strokeWidth={0.9}
            />
            <text
              x={midX}
              y={y + 21}
              textAnchor="middle"
              fontFamily="var(--font-mono)"
              fontSize={9.5}
              fontWeight={700}
              fill={pCol.text}
            >
              {st.badge}
            </text>
          </g>
        );
      })}
    </svg>
  );
}

export function IpcLabView({
  arch,
  snapshot,
  results,
  runningTarget,
  onRunTarget,
  onReset,
  onOpenSources,
}: IpcLabViewProps) {
  const [selectedCase, setSelectedCase] = useState<IpcLabCaseId>('topo');
  const [showRaw, setShowRaw] = useState(false);

  const busy = Boolean(snapshot?.busy);
  const ready = Boolean(snapshot?.ready);
  const profile = ARCH_PROFILES[arch];
  const fusedCoreServices = (
    ['procd', 'timerd', 'vfsd', 'xv6fsd', 'virtio_diskd', 'consoled', 'uartd'] as const
  ).filter((s) => snapshot?.services[s]?.status === 'fused');
  const coreBlocked = fusedCoreServices.length > 0;

  const passedCount = IPC_LAB_ORDER.filter(
    (id) => results[`${arch}:${id}`]?.passed
  ).length;

  const meta = IPC_LAB_CATALOG[selectedCase];
  const activeResult = results[`${arch}:${selectedCase}`];

  const renderMetricComparison = (res: IpcLabCaseResult) => {
    if (res.metrics.length < 2) return null;
    const [a, b] = res.metrics;
    const maxWall = Math.max(1, a.wallMs, b.wallMs);
    // In 'async', index 1 (pipelined) is faster; in 'bench', index 0 (direct IPC) is faster.
    const ratio =
      res.id === 'async'
        ? a.wallMs > 0 && b.wallMs > 0
          ? a.wallMs / b.wallMs
          : null
        : b.wallMs > 0 && a.wallMs > 0
          ? b.wallMs / a.wallMs
          : null;

    return (
      <div className="ipclab-compare-box">
        <div className="ipclab-compare-head">
          <span>实机耗时对比（宿主机实测 wallMs + 客户机 uptime ticks）</span>
          {ratio !== null && (
            <span className={`status-pill ${ratio >= 1.1 ? 'protected' : ''}`}>
              {ratio >= 1.1 ? `实测提速 ~${ratio.toFixed(1)}×` : `耗时比 ${ratio.toFixed(2)}×`}
            </span>
          )}
        </div>
        {res.metrics.map((m, idx) => {
          // Floor bar width at 4% so fast paths stay visible next to slow baselines.
          const pct = Math.max(4, Math.round((m.wallMs / maxWall) * 100));
          const isFastBar =
            (res.id === 'async' && idx === 1) || (res.id === 'bench' && idx === 0);
          return (
            <div key={m.key} className="ipclab-bar-row">
              <div className="ipclab-bar-meta">
                <span className="ipclab-bar-label">{m.label}</span>
                <span className="ipclab-bar-val">
                  <strong>{m.wallMs} ms</strong> · {m.ticks} tick
                  {m.count ? ` · ${m.count} 次` : ''}
                  {m.extra?.peak ? ` · peak=${m.extra.peak}` : ''}
                </span>
              </div>
              <div className="bar-track">
                <div
                  className={isFastBar ? 'bar-fill-micro active-arch' : 'bar-fill-mono'}
                  style={{ width: `${pct}%` }}
                />
              </div>
            </div>
          );
        })}
        <div className="ipclab-compare-note">
          注：客户机 <code>uptime()</code> 分辨率为 10 Hz（≈100 ms/tick），宿主机 <code>wallMs</code> 为 UART 流式阶段实测墙钟耗时。
        </div>
      </div>
    );
  };

  return (
    <>
      <div className="mod-header">
        <div className="mod-title-group">
          <span className="mod-title">IPC 核心机制实机攻防与对比实验</span>
          <span className="ipclab-sub-tag">零内核改动 · /ipcdemo 现有 Syscall 实测</span>
        </div>
        <div className="ipclab-head-actions">
          <span className="ipclab-arch-pill">
            {profile.shortLabel} · {passedCount}/5 已实测
          </span>
          <button
            type="button"
            className="btn-kill"
            style={{ padding: '4px 11px', fontSize: 11.5 }}
            disabled={!ready || busy || coreBlocked}
            onClick={() => void onRunTarget('all')}
          >
            <span>{runningTarget === 'all' ? '⏳' : '▶'}</span>
            <span>
              {runningTarget === 'all' ? '正在执行全部 5 项...' : '一键运行全部 5 项实机实验'}
            </span>
          </button>
        </div>
      </div>

      <div className="panel-scroll">
        {coreBlocked && (
          <div className="fuse-warning-banner">
            <span>
              <strong>核心服务已熔断：</strong>
              <code>{fusedCoreServices.join(', ')}</code> 端点已关闭，无法加载运行 <code>/ipcdemo</code>，请冷重启恢复。
            </span>
            <button
              type="button"
              className="chip-btn primary"
              disabled={busy}
              onClick={onReset}
            >
              ↺ 点击 RESET 恢复
            </button>
          </div>
        )}

        {/* Top 5 Interactive Experiment Cards */}
        <div className="ipclab-cards-grid" data-guide-target="ipc-lab-cards">
          {IPC_LAB_ORDER.map((id) => {
            const c = IPC_LAB_CATALOG[id];
            const res = results[`${arch}:${id}`];
            const isSelected = selectedCase === id;
            const isRunning = runningTarget === id || runningTarget === 'all';
            return (
              <div
                key={id}
                role="button"
                tabIndex={0}
                className={`ipclab-card ${isSelected ? 'active' : ''} ${
                  res ? (res.passed ? 'passed' : 'failed') : ''
                }`}
                onClick={() => setSelectedCase(id)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter' || e.key === ' ') {
                    e.preventDefault();
                    setSelectedCase(id);
                  }
                }}
              >
                <div className="ipclab-card-top">
                  <span className={`ipclab-cat ${c.category}`}>
                    {c.index} · {c.categoryLabel}
                  </span>
                  {res ? (
                    <span className={`status-pill ${res.passed ? 'protected' : 'fused'}`}>
                      {res.passed ? 'PASS' : 'FAIL'}
                    </span>
                  ) : (
                    <span className="status-pill">待实测</span>
                  )}
                </div>
                <div className="ipclab-card-title">{c.title}</div>
                <div className="ipclab-card-tag">{c.tagline}</div>
                <div className="ipclab-card-foot">
                  <span className="ipclab-card-time">
                    {res
                      ? `${res.wallMs} ms · ${res.ticks}t · ${res.checks.length} 项`
                      : c.syscalls.slice(0, 2).join(' · ')}
                  </span>
                  <button
                    type="button"
                    className="chip-btn primary"
                    style={{ padding: '2px 7px', fontSize: 10.5 }}
                    disabled={!ready || busy || coreBlocked}
                    onClick={(e) => {
                      e.stopPropagation();
                      setSelectedCase(id);
                      void onRunTarget(id);
                    }}
                  >
                    {isRunning ? '执行中…' : '▶ 运行'}
                  </button>
                </div>
              </div>
            );
          })}
        </div>

        {/* Selected Case Detail: Left Swimlane + Comparison, Right Real Checkpoints */}
        <div className="ipclab-detail-grid">
          <div className="ipclab-panel">
            <div className="ipclab-panel-head">
              <div>
                <div className="ipclab-panel-title">
                  {meta.index} {meta.title} · 交互泳道图
                </div>
                <div className="ipclab-panel-sub">
                  {activeResult
                    ? `实机数据来自当前 ${profile.fullName} QEMU 会话（总耗时 ${activeResult.wallMs} ms / ${activeResult.ticks} ticks）`
                    : '尚未运行：下方为实验流程预览，点击「▶ 运行」后将填入真实进程 PID、实机返回码与耗时'}
                </div>
              </div>
              <span className={`status-pill ${activeResult ? 'verified' : ''}`}>
                {activeResult ? '实机已采集' : '流程预览'}
              </span>
            </div>

            <div className="swimlane-frame">
              <IpcSwimlaneSvg caseId={selectedCase} result={activeResult} />
            </div>

            {activeResult && renderMetricComparison(activeResult)}
          </div>

          <div className="ipclab-panel">
            <div className="ipclab-panel-head">
              <div>
                <div className="ipclab-panel-title">实机返回码与断言核验</div>
                <div className="ipclab-panel-sub">{meta.summary}</div>
              </div>
              <button
                type="button"
                className="btn-outline-sm"
                onClick={() => onOpenSources(`${meta.title} · 相关源码`, meta.sources)}
              >
                <span style={{ fontFamily: 'var(--font-mono)', fontWeight: 700 }}>&lt;/&gt;</span>
                查看源码
              </button>
            </div>

            <div className="ipclab-syscalls-row">
              <span className="hw-k">涉及 Syscall</span>
              {meta.syscalls.map((sc) => (
                <code key={sc} className="ipclab-sc-chip">
                  {sc}()
                </code>
              ))}
            </div>

            {activeResult ? (
              <>
                <div className="ipclab-checks-wrap">
                  <table className="ipclab-table">
                    <thead>
                      <tr>
                        <th style={{ width: '36%' }}>操作 / 攻防项</th>
                        <th style={{ width: '32%' }}>实机返回</th>
                        <th style={{ width: '32%' }}>观测细节</th>
                      </tr>
                    </thead>
                    <tbody>
                      {activeResult.checks.map((chk) => (
                        <tr key={chk.id}>
                          <td className="mono-cell op-cell">{chk.op}</td>
                          <td className="mono-cell">
                            <span
                              className={`rc-badge ${
                                !chk.ok
                                  ? 'fail'
                                  : chk.rc === 0
                                    ? 'ok'
                                    : 'blocked'
                              }`}
                              title={chk.ok ? '断言通过 (PASS)' : `期望 ${chk.expect}，实际 ${chk.rc}`}
                            >
                              {chk.ok ? '✓ ' : '✕ '}
                              {fmtRc(chk.rc, chk.op)}
                            </span>
                          </td>
                          <td className="mono-cell detail-cell">
                            {chk.detail.replace(/,/g, ', ')}
                          </td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                </div>

                <div className="ipclab-raw-bar">
                  <span style={{ fontFamily: 'var(--font-mono)', fontSize: 10.5, color: 'var(--ink-muted)' }}>
                    参与进程：
                    {activeResult.actors
                      .map(
                        (a) =>
                          `${a.role}#${a.pid}${a.tier !== undefined && a.tier > 0 ? `(T${a.tier})` : ''}`
                      )
                      .join(' · ')}
                  </span>
                  <button
                    type="button"
                    className="chip-btn"
                    style={{ padding: '2px 7px', fontSize: 10.5 }}
                    onClick={() => setShowRaw((v) => !v)}
                  >
                    {showRaw ? '收起原始输出' : '查看原始输出'}
                  </button>
                </div>

                {showRaw && <pre className="ipclab-raw-pre">{activeResult.raw}</pre>}
              </>
            ) : (
              <div className="ipclab-empty-box">
                <div>当前架构（{profile.shortLabel}）尚未运行本项实机实验。</div>
                <button
                  type="button"
                  className="btn-kill"
                  style={{ padding: '6px 14px', fontSize: 12 }}
                  disabled={!ready || busy || coreBlocked}
                  onClick={() => void onRunTarget(selectedCase)}
                >
                  <span>▶</span>
                  <span>立即在实机运行 ipcdemo {selectedCase}</span>
                </button>
              </div>
            )}
          </div>
        </div>
      </div>
    </>
  );
}
