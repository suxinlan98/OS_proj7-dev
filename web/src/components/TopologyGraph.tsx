// SPDX-License-Identifier: BSD-2-Clause
// Interactive 12-node multi-tier DAG topology graph (sh + init + 9 core services + Kernel TCB)
// with EIPC_TOPO rail, privilege boundary, protocol/Slice Badge pills, staged hop-by-hop
// architectural IPC relay animation, and zero-fake event-driven causal fault/recovery pulses.

import { useEffect, useMemo, useRef, useState } from 'react';
import {
  ARCH_PROFILES,
  formatKib,
  formatSignedPct,
} from '../../shared/catalog';
import type {
  Arch,
  KernelMetrics,
  PulseEvent,
  PulseHop,
  SelectableNodeId,
  ServiceId,
  SessionSnapshot,
} from '../../shared/protocol';
import type { GuideSpotlightTargetId } from '../scenarios/guide';

interface TopologyGraphProps {
  snapshot: SessionSnapshot | null;
  arch: Arch;
  kernelMetrics: KernelMetrics | null;
  selectedNode: SelectableNodeId;
  activeGuideSpotlight?: GuideSpotlightTargetId | null;
  activePulses: PulseEvent[];
  latestRelayPulse: PulseEvent | null;
  latestRelayReceivedAt: number | null;
  slowMotion: boolean;
  onToggleSlowMotion: () => void;
  onSelectNode: (node: SelectableNodeId) => void;
  onOpenTopoSource: () => void;
}

const HOP_DURATION_MS = 280;
const HOP_DURATION_SLOW_MS = 900;

// ---- SVG Grid (viewBox 0 0 920 546) ----
// Tiers: T0 y=18..76, T105/110 y=124..182, T120 y=234..300, T130/135 y=352..418,
// boundary y=459, Kernel TCB y=474..536. Rails: USER x=10..36, cards x=126..852,
// init supervision corridor x=873, EIPC_TOPO rail x=886..912.
const EDGE_PATHS: Record<string, string> = {
  // Tier 0: sh -> init (read-only CAP_NAME_SRVD) & Tier 0 -> Tier 105 / 110 / 135
  'sh-init': 'M 560 47 L 631 47',
  'sh-vfsd': 'M 290 76 L 290 123',
  'sh-procd': 'M 518 76 L 518 100 L 656 100 L 656 123',
  'sh-timerd': 'M 776 294 L 776 351',
  'init-procd': 'M 718 76 L 718 123',
  'procd-init': 'M 816 123 L 816 77',
  // Dedicated unobstructed init supervision corridor (x=873) between lanes (x=860) and EIPC_TOPO rail (x=886)
  'init-vfsd': 'M 852 47 L 873 47 L 873 153 L 861 153',
  'init-xv6fsd': 'M 852 47 L 873 47 L 873 267 L 861 267',
  'init-ext2d': 'M 852 47 L 873 47 L 873 267 L 861 267',
  'init-fat32d': 'M 852 47 L 873 47 L 873 267 L 861 267',
  'init-consoled': 'M 852 47 L 873 47 L 873 267 L 861 267',
  'init-virtio_diskd': 'M 852 47 L 873 47 L 873 385 L 861 385',
  'init-uartd': 'M 852 47 L 873 47 L 873 385 L 861 385',
  'init-timerd': 'M 852 47 L 873 47 L 873 385 L 861 385',

  // Tier 105 -> Tier 110 (strictly downward in topo_tier: 105 -> 110)
  'procd-vfsd': 'M 632 158 L 561 158',

  // Tier 110 -> Tier 120
  'vfsd-xv6fsd': 'M 317 182 L 317 208 L 187 208 L 187 233',
  'vfsd-ext2d': 'M 317 182 L 317 233',
  'vfsd-fat32d': 'M 317 182 L 317 208 L 447 208 L 447 233',
  'vfsd-consoled': 'M 540 182 L 540 233',

  // Portal (init / sh / Tier 0..130) -> Tier 135 leaf timerd (procd does not call timerd)
  'upper-timerd': 'M 776 294 L 776 351',

  // Tier 120 -> Tier 130 (plus uartd -> consoled CAP_N upward)
  'xv6fsd-virtio': 'M 187 300 L 187 351',
  'ext2d-virtio': 'M 317 300 L 317 351',
  'fat32d-virtio': 'M 447 300 L 447 351',
  'consoled-uartd': 'M 572 300 L 572 351',
  'uartd-consoled': 'M 642 351 L 642 301',

  // Privilege boundary crossings -> Kernel TCB
  'virtio-kernel': 'M 206 418 L 206 473',
  'uartd-kernel': 'M 604 418 L 604 473',
  'timerd-kernel': 'M 776 418 L 776 473',
};

interface PolylineGeom {
  pts: Array<{ x: number; y: number }>;
  segLens: number[];
  totalLen: number;
}

// Memoized polyline arc-length sampler for RAF packet motion (reverse=true for return hops).
const POLYLINE_CACHE = new Map<string, PolylineGeom>();

function parsePolyline(pathD: string): PolylineGeom {
  const cached = POLYLINE_CACHE.get(pathD);
  if (cached) return cached;

  const nums = pathD.match(/-?\d+(?:\.\d+)?/g)?.map(Number) ?? [];
  const pts: Array<{ x: number; y: number }> = [];
  for (let i = 0; i + 1 < nums.length; i += 2) {
    pts.push({ x: nums[i], y: nums[i + 1] });
  }
  const segLens: number[] = [];
  let totalLen = 0;
  for (let i = 0; i + 1 < pts.length; i++) {
    const dx = pts[i + 1].x - pts[i].x;
    const dy = pts[i + 1].y - pts[i].y;
    const len = Math.hypot(dx, dy);
    segLens.push(len);
    totalLen += len;
  }
  const geom: PolylineGeom = { pts, segLens, totalLen };
  POLYLINE_CACHE.set(pathD, geom);
  return geom;
}

function sampleEdgePoint(
  edgeId: string,
  progress: number,
  reverse?: boolean
): { x: number; y: number } | null {
  const d = EDGE_PATHS[edgeId];
  if (!d) return null;
  const geom = parsePolyline(d);
  if (geom.pts.length === 0) return null;
  if (geom.pts.length === 1 || geom.totalLen <= 0) return geom.pts[0];

  const clamped = Math.max(0, Math.min(1, progress));
  let dist = (reverse ? 1 - clamped : clamped) * geom.totalLen;
  for (let i = 0; i < geom.segLens.length; i++) {
    const seg = geom.segLens[i];
    if (dist <= seg || i === geom.segLens.length - 1) {
      const ratio = seg > 0 ? Math.max(0, Math.min(1, dist / seg)) : 0;
      const a = geom.pts[i];
      const b = geom.pts[i + 1];
      return {
        x: a.x + (b.x - a.x) * ratio,
        y: a.y + (b.y - a.y) * ratio,
      };
    }
    dist -= seg;
  }
  return geom.pts[geom.pts.length - 1];
}

function relatedEdgesFor(selected: SelectableNodeId): Set<string> {
  switch (selected) {
    case 'sh':
      return new Set(['sh-init', 'sh-vfsd', 'sh-procd', 'sh-timerd']);
    case 'kernel':
      return new Set(['virtio-kernel', 'uartd-kernel', 'timerd-kernel']);
    case 'init':
      return new Set(['sh-init', 'init-procd', 'procd-init', 'init-timerd', 'upper-timerd']);
    case 'procd':
      return new Set(['sh-procd', 'init-procd', 'procd-init', 'procd-vfsd']);
    case 'vfsd':
      return new Set([
        'sh-vfsd',
        'procd-vfsd',
        'vfsd-xv6fsd',
        'vfsd-ext2d',
        'vfsd-fat32d',
        'vfsd-consoled',
      ]);
    case 'xv6fsd':
      return new Set(['vfsd-xv6fsd', 'xv6fsd-virtio']);
    case 'ext2d':
      return new Set(['vfsd-ext2d', 'ext2d-virtio']);
    case 'fat32d':
      return new Set(['vfsd-fat32d', 'fat32d-virtio']);
    case 'consoled':
      return new Set(['vfsd-consoled', 'consoled-uartd', 'uartd-consoled']);
    case 'virtio_diskd':
      return new Set([
        'xv6fsd-virtio',
        'ext2d-virtio',
        'fat32d-virtio',
        'virtio-kernel',
      ]);
    case 'uartd':
      return new Set(['consoled-uartd', 'uartd-consoled', 'uartd-kernel']);
    case 'timerd':
      return new Set(['upper-timerd', 'sh-timerd', 'init-timerd', 'timerd-kernel']);
  }
}

function pulseStrokeColor(kind: PulseEvent['kind']): string {
  switch (kind) {
    case 'notify':
      return '#15803D';
    case 'dead':
      return '#DC2626';
    case 'dma':
    case 'sync':
      return '#EA580C';
    case 'init':
      return '#1A1A18';
  }
}

function hopStrokeColor(hop: PulseHop): string {
  if (hop.kind === 'notify') return '#15803D';
  if (hop.kind === 'dead') return '#DC2626';
  if (hop.kind === 'dma') return '#C2410C';
  if (hop.direction === 'up') return '#0F766E';
  return '#EA580C';
}

function ledColor(status?: string): string {
  switch (status) {
    case 'healthy':
      return '#22C55E';
    case 'protected':
      return '#1A1A18';
    case 'recovering':
      return '#EA580C';
    case 'fused':
      return '#DC2626';
    default:
      return '#A8A69E';
  }
}

function nodeShortName(id: SelectableNodeId): string {
  return id === 'kernel' ? 'Kernel TCB' : id;
}

export function TopologyGraph({
  snapshot,
  arch,
  kernelMetrics,
  selectedNode,
  activeGuideSpotlight,
  activePulses,
  latestRelayPulse,
  latestRelayReceivedAt,
  slowMotion,
  onToggleSlowMotion,
  onSelectNode,
  onOpenTopoSource,
}: TopologyGraphProps) {
  const [topoHovered, setTopoHovered] = useState(false);
  const [replayNonce, setReplayNonce] = useState(0);
  const [relayAnim, setRelayAnim] = useState<{
    pulseId: string;
    hopIndex: number;
    progress: number;
    running: boolean;
  } | null>(null);
  const rafRef = useRef<number | null>(null);
  // Mirror slowMotion in a ref so toggling 0.3× updates mid-flight without resetting progress.
  const slowMotionRef = useRef(slowMotion);
  slowMotionRef.current = slowMotion;
  const lastPlayedKeyRef = useRef<string | null>(null);

  const profile = ARCH_PROFILES[arch];
  const highlightedEdges = useMemo(
    () => relatedEdgesFor(selectedNode),
    [selectedNode]
  );

  // Staged hop-by-hop architectural relay animation driver.
  useEffect(() => {
    if (rafRef.current !== null) {
      window.cancelAnimationFrame(rafRef.current);
      rafRef.current = null;
    }

    const hops = latestRelayPulse?.hops;
    if (!latestRelayPulse || !hops || hops.length === 0) {
      setRelayAnim(null);
      return;
    }

    // Only auto-play pulses received within 3s unless the user clicked Replay.
    const playKey = `${latestRelayPulse.id}:${replayNonce}`;
    const refTs = latestRelayReceivedAt ?? Date.now();
    const isFresh = Date.now() - refTs < 3000;
    const isExplicitReplay =
      replayNonce > 0 && lastPlayedKeyRef.current !== playKey;
    if (!isFresh && !isExplicitReplay) {
      setRelayAnim({
        pulseId: latestRelayPulse.id,
        hopIndex: hops.length - 1,
        progress: 1,
        running: false,
      });
      return;
    }
    lastPlayedKeyRef.current = playKey;

    // Respect OS reduced-motion by centering a static marker per hop.
    const reducedMotion =
      typeof window !== 'undefined' &&
      window.matchMedia?.('(prefers-reduced-motion: reduce)').matches;
    const pulseId = latestRelayPulse.id;
    let lastTs = performance.now();
    let hopIndex = 0;
    let hopProgress = 0;

    // Clamp frame dt (<=120ms) to survive background-tab throttling; carry remainder across hops.
    const tick = (now: number) => {
      const dt = Math.max(0, Math.min(120, now - lastTs));
      lastTs = now;
      const perHopMs = reducedMotion
        ? slowMotionRef.current
          ? 450
          : 160
        : slowMotionRef.current
          ? HOP_DURATION_SLOW_MS
          : HOP_DURATION_MS;
      hopProgress += dt / perHopMs;
      while (hopProgress >= 1 && hopIndex < hops.length) {
        hopProgress -= 1;
        hopIndex += 1;
      }
      if (hopIndex >= hops.length) {
        setRelayAnim({
          pulseId,
          hopIndex: hops.length - 1,
          progress: 1,
          running: false,
        });
        rafRef.current = null;
        return;
      }
      setRelayAnim({
        pulseId,
        hopIndex,
        progress: reducedMotion ? 0.5 : hopProgress,
        running: true,
      });
      rafRef.current = window.requestAnimationFrame(tick);
    };

    setRelayAnim({
      pulseId,
      hopIndex: 0,
      progress: reducedMotion ? 0.5 : 0,
      running: true,
    });
    rafRef.current = window.requestAnimationFrame(tick);
    return () => {
      if (rafRef.current !== null) {
        window.cancelAnimationFrame(rafRef.current);
        rafRef.current = null;
      }
    };
  }, [latestRelayPulse, latestRelayReceivedAt, replayNonce]);

  const activeHops = latestRelayPulse?.hops ?? [];
  const isRelaying = Boolean(
    relayAnim?.running &&
      latestRelayPulse &&
      relayAnim.pulseId === latestRelayPulse.id &&
      activeHops.length > 0
  );
  const currentHop: PulseHop | null = isRelaying
    ? (activeHops[relayAnim!.hopIndex] ?? null)
    : null;

  const activeRelayNodes = useMemo(() => {
    const s = new Set<SelectableNodeId>();
    if (currentHop) {
      s.add(currentHop.fromNode);
      s.add(currentHop.toNode);
    }
    return s;
  }, [currentHop]);

  const instantPulses = useMemo(
    () => activePulses.filter((p) => !p.hops || p.hops.length === 0),
    [activePulses]
  );

  const svc = (id: ServiceId) => snapshot?.services[id];

  const hasPidTransition = (id: ServiceId) => {
    const s = svc(id);
    return Boolean(s && s.verified && s.prevPid !== null && s.pid !== null && s.prevPid !== s.pid);
  };

  // Compact single-PID label for narrow cards (never overflows into the service title)
  const shortPidLabel = (id: ServiceId) => {
    const s = svc(id);
    if (!s) return '#?';
    if (s.status === 'fused') return '已熔断';
    if (s.status === 'recovering') return '重建中';
    if (s.pid === null) return '…';
    return `#${s.pid}`;
  };

  const pidLabel = (id: ServiceId) => {
    const s = svc(id);
    if (!s) return '#?';
    if (s.status === 'fused') return '已熔断';
    if (s.status === 'recovering') return '重建中…';
    if (s.pid === null) return '…';
    if (s.verified && s.prevPid !== null && s.prevPid !== s.pid) {
      return `${s.prevPid}→${s.pid}`;
    }
    return `#${s.pid}`;
  };

  const pidLabelFill = (id: ServiceId) => {
    const s = svc(id);
    if (!s) return '#7D7B73';
    if (s.status === 'fused') return '#DC2626';
    if (s.status === 'recovering') return '#EA580C';
    if (s.verified && s.prevPid !== null && s.prevPid !== s.pid) return '#EA580C';
    return '#7D7B73';
  };

  const nodeStatusClass = (id: SelectableNodeId) => {
    const classes: string[] = [];
    if (selectedNode === id) classes.push('selected');
    if (activeRelayNodes.has(id)) classes.push('relay-active');
    if (id !== 'sh' && id !== 'kernel') {
      const st = svc(id)?.status;
      if (st === 'fused') classes.push('fused');
      if (st === 'recovering') classes.push('recovering');
    }
    return classes.join(' ');
  };

  const edgeStroke = (edgeId: string, base = '#7B7971') =>
    highlightedEdges.has(edgeId) ? '#EA580C' : base;

  const edgeWidth = (edgeId: string) =>
    highlightedEdges.has(edgeId) ? 1.85 : 1.25;

  const edgeMarker = (edgeId: string) =>
    highlightedEdges.has(edgeId) ? 'url(#arrow-orange)' : 'url(#arrow-ink)';

  const virtioSvc = svc('virtio_diskd');
  const ext2Mounted = snapshot?.volumes.ext2.mounted ?? false;
  const fatMounted = snapshot?.volumes.fat32.mounted ?? false;

  // Priority: active relay hop > emerald CAP_N base > selected node edge > neutral.
  const pillToneFor = (
    edges: string[],
    base: 'neutral' | 'emerald' = 'neutral'
  ): 'neutral' | 'orange' | 'emerald' | 'teal' => {
    if (currentHop && edges.includes(currentHop.edge)) {
      if (currentHop.kind === 'notify') return 'emerald';
      if (currentHop.direction === 'up') return 'teal';
      return 'orange';
    }
    if (base === 'emerald') return 'emerald';
    return edges.some((e) => highlightedEdges.has(e)) ? 'orange' : 'neutral';
  };

  const pillBadge = (
    cx: number,
    cy: number,
    w: number,
    text: string,
    tone: 'neutral' | 'orange' | 'emerald' | 'teal',
    h = 18
  ) => {
    const fill =
      tone === 'orange'
        ? '#FFF3EB'
        : tone === 'emerald'
          ? '#ECFDF3'
          : tone === 'teal'
            ? '#F0FDFA'
            : '#FFFFFF';
    const stroke =
      tone === 'orange'
        ? '#F3A67C'
        : tone === 'emerald'
          ? '#86EFAC'
          : tone === 'teal'
            ? '#5EEAD4'
            : '#D4D2C9';
    const textFill =
      tone === 'orange'
        ? '#C2410C'
        : tone === 'emerald'
          ? '#15803D'
          : tone === 'teal'
            ? '#0F766E'
            : '#4C4B45';
    return (
      <g>
        <rect
          x={cx - w / 2}
          y={cy - h / 2}
          width={w}
          height={h}
          rx={h / 2}
          fill={fill}
          stroke={stroke}
          strokeWidth={1}
        />
        <text
          x={cx}
          y={cy + 3.2}
          textAnchor="middle"
          fontFamily="var(--font-mono)"
          fontSize={9.4}
          fontWeight={600}
          fill={textFill}
        >
          {text}
        </text>
      </g>
    );
  };

  const packetPos =
    currentHop && relayAnim
      ? sampleEdgePoint(currentHop.edge, relayAnim.progress, currentHop.reversePath)
      : null;

  const hopDirClass = currentHop
    ? currentHop.kind === 'notify'
      ? 'notify'
      : currentHop.direction === 'up'
        ? 'up'
        : 'down'
    : '';

  const hopDirLabel = currentHop
    ? currentHop.kind === 'notify'
      ? '↑ 异步通知'
      : currentHop.direction === 'up'
        ? '↑ 分层回传'
        : '↓ 分层下行'
    : '';

  return (
    <div className="topology-wrap">
      {/* ====== Staged Architectural IPC Call-Path Strip (zero SVG overlap) ====== */}
      <div className="ipc-relay-strip" aria-live="polite">
        {isRelaying && currentHop && relayAnim ? (
          <div className="relay-strip-main">
            <span className={`relay-dir-pill ${hopDirClass}`}>
              {hopDirLabel} {relayAnim.hopIndex + 1}/{activeHops.length}
            </span>
            <span className="relay-route">
              {nodeShortName(currentHop.fromNode)} → {nodeShortName(currentHop.toNode)}
            </span>
            <span className="relay-meta-chip proto">{currentHop.protocol}</span>
            <span className="relay-meta-chip iso">{currentHop.isolation}</span>
            {latestRelayPulse?.command && (
              <span className="relay-cmd-tag" title={`触发命令：${latestRelayPulse.command}`}>
                $ {latestRelayPulse.command}
              </span>
            )}
          </div>
        ) : latestRelayPulse && activeHops.length > 0 ? (
          <div className="relay-strip-main">
            <span className="relay-dir-pill idle">最近调用路径</span>
            <span className="relay-cmd-tag" title={latestRelayPulse.command}>
              $ {latestRelayPulse.command ?? latestRelayPulse.label ?? 'command'}
            </span>
            <span className="relay-idle-desc">
              {activeHops.length} 跳微内核分层往返（{latestRelayPulse.label ?? 'IPC 闭环'}）
            </span>
            <button
              type="button"
              className="relay-replay-btn"
              onClick={() => setReplayNonce((n) => n + 1)}
              title="按微内核分层重新播放上次真实命令的逐跳架构示意（不向实机重发命令）"
            >
              ↺ 重放逐跳示意
            </button>
          </div>
        ) : (
          <div className="relay-strip-main">
            <span className="relay-dir-pill idle">等待实机命令</span>
            <span className="relay-idle-desc">
              执行 ps / 挂载 / 读写命令后，沿 Tier 0 → 105 → 110 → 120 → 130/135 → TCB 逐跳接力示意
            </span>
          </div>
        )}
        <div className="relay-strip-right">
          <button
            type="button"
            className={`relay-slow-chip ${slowMotion ? 'active' : ''}`}
            onClick={onToggleSlowMotion}
            title={
              slowMotion
                ? '当前为 0.3× 慢动作（每跳 900 ms，点击恢复 1× 标准速度）'
                : '切换 0.3× 慢动作逐跳观察 IPC 协议与隔离边界（不影响实机真实耗时）'
            }
          >
            {slowMotion ? '0.3× 慢动作' : '1× 动画'}
          </button>
          <span
            className="relay-disclaimer"
            title="由真实 QEMU 命令触发的微内核分层架构调用路径示意，展示所经协议层与隔离边界；不虚构微秒延迟或假抓包数据。"
          >
            架构路径示意 · 非抓包
          </span>
        </div>
      </div>

      <div className="topology-stage">
        {topoHovered && (
          <div className="topo-tooltip">
            <div style={{ fontWeight: 700, marginBottom: 4 }}>
              EIPC_TOPO · 内核强制单向调用拓扑截断
            </div>
            <div>
              <code>caller-&gt;topo_tier &gt;= ep-&gt;receiver-&gt;topo_tier → EIPC_TOPO</code>
            </div>
            <div style={{ marginTop: 4, color: '#cfcdc4' }}>
              服务 Tier 由 <code>init</code> 在 FROZEN 预启动窗锁定（<code>procd 105 → vfsd 110 → FS/consoled 120 → drv 130 → timerd 135</code>），同层横向或逆向上呼在内核态即时截断。点击右侧标尺可直达源码。
            </div>
          </div>
        )}

        <svg
          className="topology-svg"
          viewBox="0 0 920 546"
          preserveAspectRatio="xMidYMid meet"
          role="img"
          aria-label="HN-xv6 9 服务微内核分层架构与 IPC 通信图谱"
        >
          <defs>
            <marker
              id="arrow-ink"
              viewBox="0 0 10 10"
              refX="8.5"
              refY="5"
              markerWidth="6"
              markerHeight="6"
              orient="auto-start-reverse"
            >
              <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#7B7971" />
            </marker>
            <marker
              id="arrow-orange"
              viewBox="0 0 10 10"
              refX="8.5"
              refY="5"
              markerWidth="6.5"
              markerHeight="6.5"
              orient="auto-start-reverse"
            >
              <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#EA580C" />
            </marker>
            <marker
              id="arrow-green"
              viewBox="0 0 10 10"
              refX="8.5"
              refY="5"
              markerWidth="6"
              markerHeight="6"
              orient="auto-start-reverse"
            >
              <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#15803D" />
            </marker>
          </defs>

          {/* Left vertical rail: USER SPACE */}
          <g>
            <rect
              x={10}
              y={10}
              width={26}
              height={414}
              rx={8}
              fill="#EFECE4"
              stroke="#D6D4CC"
              strokeWidth={1}
            />
            <text
              x={23}
              y={217}
              textAnchor="middle"
              fontFamily="var(--font-mono)"
              fontSize={9.6}
              fontWeight={600}
              fill="#6E6C64"
              letterSpacing="0.06em"
              transform="rotate(-90 23 217)"
            >
              用户态隔离地址空间 · 9 核心服务 DAG
            </text>
          </g>

          {/* Right vertical rail: EIPC_TOPO (interactive) */}
          <g
            className="topo-rail-btn"
            onMouseEnter={() => setTopoHovered(true)}
            onMouseLeave={() => setTopoHovered(false)}
            onClick={onOpenTopoSource}
          >
            <rect
              x={886}
              y={10}
              width={26}
              height={414}
              rx={8}
              fill="#F4F3EE"
              stroke="#D6D4CC"
              strokeWidth={1}
            />
            <text
              x={899}
              y={217}
              textAnchor="middle"
              fontFamily="var(--font-mono)"
              fontSize={9.6}
              fontWeight={600}
              fill={topoHovered ? '#EA580C' : '#6E6C64'}
              letterSpacing="0.05em"
              transform="rotate(90 899 217)"
            >
              EIPC_TOPO · 同步调用单向下行 ↓
            </text>
          </g>

          {/* ====== 4 Alternating Horizontal Lanes (right edge x=860 leaves clean corridor x=860..886 for init supervision bus) ====== */}
          {/* Tier 0 */}
          <rect x={44} y={10} width={816} height={74} rx={9} fill="#F2F1EC" stroke="#E0DED6" />
          <text x={54} y={43} fontSize={11.5} fontWeight={600} fill="#3F3E39">
            应用与监管
          </text>
          <text x={54} y={58} fontFamily="var(--font-mono)" fontSize={10} fill="#848279">
            Tier 0
          </text>

          {/* Tier 105 / 110 */}
          <rect x={44} y={116} width={816} height={74} rx={9} fill="#ECEBE5" stroke="#DFDDD5" />
          <text x={54} y={148} fontSize={11.5} fontWeight={600} fill="#3F3E39">
            进程与 VFS
          </text>
          <text x={54} y={164} fontFamily="var(--font-mono)" fontSize={9.6} fill="#848279">
            T105 · T110
          </text>

          {/* Tier 120 */}
          <rect x={44} y={226} width={816} height={82} rx={9} fill="#F2F1EC" stroke="#E0DED6" />
          <text x={54} y={258} fontSize={11.5} fontWeight={600} fill="#3F3E39">
            文件系统
          </text>
          <text x={54} y={273} fontSize={11.5} fontWeight={600} fill="#3F3E39">
            与终端层
          </text>
          <text x={54} y={289} fontFamily="var(--font-mono)" fontSize={10} fill="#848279">
            Tier 120
          </text>

          {/* Tier 130 / 135 */}
          <rect x={44} y={344} width={816} height={80} rx={9} fill="#ECEBE5" stroke="#DFDDD5" />
          <text x={54} y={375} fontSize={11.5} fontWeight={600} fill="#3F3E39">
            硬件驱动
          </text>
          <text x={54} y={390} fontSize={11.5} fontWeight={600} fill="#3F3E39">
            与定时器
          </text>
          <text x={54} y={406} fontFamily="var(--font-mono)" fontSize={9.6} fill="#848279">
            T130 · T135
          </text>

          {/* ====== Static Edges ====== */}
          {/* Tier 0: sh -> init (read-only srvd) */}
          <path
            d={EDGE_PATHS['sh-init']}
            fill="none"
            stroke={edgeStroke('sh-init')}
            strokeWidth={edgeWidth('sh-init')}
            markerEnd={edgeMarker('sh-init')}
          />

          {/* Tier 0 -> Tier 105 / 110 */}
          <path
            d={EDGE_PATHS['sh-vfsd']}
            fill="none"
            stroke={edgeStroke('sh-vfsd')}
            strokeWidth={edgeWidth('sh-vfsd')}
            markerEnd={edgeMarker('sh-vfsd')}
          />
          <path
            d={EDGE_PATHS['sh-procd']}
            fill="none"
            stroke={edgeStroke('sh-procd')}
            strokeWidth={edgeWidth('sh-procd')}
            markerEnd={edgeMarker('sh-procd')}
          />
          <path
            d={EDGE_PATHS['init-procd']}
            fill="none"
            stroke={edgeStroke('init-procd')}
            strokeWidth={edgeWidth('init-procd')}
            markerEnd={edgeMarker('init-procd')}
          />
          <path
            d={EDGE_PATHS['procd-init']}
            fill="none"
            stroke="#15803D"
            strokeWidth={highlightedEdges.has('procd-init') ? 2.1 : 1.45}
            strokeDasharray="4 3"
            markerEnd="url(#arrow-green)"
          />

          {/* Dedicated unobstructed right-side init supervision bus (x=873, clear of all cards & spotlight rings) */}
          <g>
            <title>init 直接监管重启总线：经自身 dead_queue (proc_reap) 与内嵌 CPIO 按依赖层级重启全部 8 个可重启服务</title>
            <circle
              cx={852}
              cy={47}
              r={2.5}
              fill={selectedNode === 'init' ? '#EA580C' : '#7B7971'}
            />
            <path
              d="M 852 47 L 873 47 L 873 385"
              fill="none"
              stroke={selectedNode === 'init' ? '#EA580C' : '#7B7971'}
              strokeWidth={selectedNode === 'init' ? 1.65 : 1.3}
              strokeDasharray="3 3"
            />
            {[153, 267, 385].map((y) => (
              <path
                key={y}
                d={`M 873 ${y} L 861 ${y}`}
                fill="none"
                stroke={selectedNode === 'init' ? '#EA580C' : '#7B7971'}
                strokeWidth={selectedNode === 'init' ? 1.65 : 1.3}
                strokeDasharray="2.5 2"
                markerEnd={selectedNode === 'init' ? 'url(#arrow-orange)' : 'url(#arrow-ink)'}
              />
            ))}
          </g>

          {/* Tier 105 procd -> Tier 110 vfsd (strictly downward in topo_tier: 105 -> 110) */}
          <path
            d={EDGE_PATHS['procd-vfsd']}
            fill="none"
            stroke={edgeStroke('procd-vfsd')}
            strokeWidth={edgeWidth('procd-vfsd')}
            markerEnd={edgeMarker('procd-vfsd')}
          />

          {/* Tier 110 -> Tier 120 */}
          <path
            d={EDGE_PATHS['vfsd-xv6fsd']}
            fill="none"
            stroke={edgeStroke('vfsd-xv6fsd')}
            strokeWidth={edgeWidth('vfsd-xv6fsd')}
            markerEnd={edgeMarker('vfsd-xv6fsd')}
          />
          <path
            d={EDGE_PATHS['vfsd-ext2d']}
            fill="none"
            stroke={edgeStroke('vfsd-ext2d')}
            strokeWidth={edgeWidth('vfsd-ext2d')}
            markerEnd={edgeMarker('vfsd-ext2d')}
          />
          <path
            d={EDGE_PATHS['vfsd-fat32d']}
            fill="none"
            stroke={edgeStroke('vfsd-fat32d')}
            strokeWidth={edgeWidth('vfsd-fat32d')}
            markerEnd={edgeMarker('vfsd-fat32d')}
          />
          <path
            d={EDGE_PATHS['vfsd-consoled']}
            fill="none"
            stroke={edgeStroke('vfsd-consoled')}
            strokeWidth={edgeWidth('vfsd-consoled')}
            markerEnd={edgeMarker('vfsd-consoled')}
          />

          {/* Right-side timer call portal: init / sh (callable from Tier 0..130) -> Tier 135 leaf timerd */}
          <rect
            x={700}
            y={242}
            width={152}
            height={52}
            rx={7}
            fill="#FAF9F5"
            stroke={
              highlightedEdges.has('upper-timerd') ||
              highlightedEdges.has('sh-timerd') ||
              highlightedEdges.has('init-timerd')
                ? '#EA580C'
                : '#CFCBC0'
            }
            strokeWidth={1.1}
            strokeDasharray="4 3"
          />
          <text
            x={776}
            y={260}
            textAnchor="middle"
            fontFamily="var(--font-mono)"
            fontSize={9.2}
            fontWeight={700}
            fill="#4C4B45"
          >
            init / sh (0..130 可调)
          </text>
          <text
            x={776}
            y={275}
            textAnchor="middle"
            fontFamily="var(--font-mono)"
            fontSize={8.8}
            fill="#7D7B73"
          >
            CAP_TIMERD → T135 叶子
          </text>
          <text
            x={776}
            y={287}
            textAnchor="middle"
            fontFamily="var(--font-mono)"
            fontSize={8.4}
            fill="#8E8C84"
          >
            TIMER_OP_SLEEP ↓
          </text>
          <path
            d={EDGE_PATHS['upper-timerd']}
            fill="none"
            stroke={edgeStroke('upper-timerd', '#8E8C84')}
            strokeWidth={
              highlightedEdges.has('upper-timerd') ||
              highlightedEdges.has('sh-timerd') ||
              highlightedEdges.has('init-timerd')
                ? 1.85
                : 1.25
            }
            strokeDasharray="4 3"
            markerEnd={
              highlightedEdges.has('upper-timerd') ||
              highlightedEdges.has('sh-timerd') ||
              highlightedEdges.has('init-timerd')
                ? 'url(#arrow-orange)'
                : 'url(#arrow-ink)'
            }
          />

          {/* Tier 120 -> Tier 130 */}
          <path
            d={EDGE_PATHS['xv6fsd-virtio']}
            fill="none"
            stroke={edgeStroke('xv6fsd-virtio')}
            strokeWidth={edgeWidth('xv6fsd-virtio')}
            markerEnd={edgeMarker('xv6fsd-virtio')}
          />
          <path
            d={EDGE_PATHS['ext2d-virtio']}
            fill="none"
            stroke={edgeStroke('ext2d-virtio')}
            strokeWidth={edgeWidth('ext2d-virtio')}
            markerEnd={edgeMarker('ext2d-virtio')}
          />
          <path
            d={EDGE_PATHS['fat32d-virtio']}
            fill="none"
            stroke={edgeStroke('fat32d-virtio')}
            strokeWidth={edgeWidth('fat32d-virtio')}
            markerEnd={edgeMarker('fat32d-virtio')}
          />
          <path
            d={EDGE_PATHS['consoled-uartd']}
            fill="none"
            stroke={edgeStroke('consoled-uartd')}
            strokeWidth={edgeWidth('consoled-uartd')}
            markerEnd={edgeMarker('consoled-uartd')}
          />
          <path
            d={EDGE_PATHS['uartd-consoled']}
            fill="none"
            stroke="#15803D"
            strokeWidth={highlightedEdges.has('uartd-consoled') ? 2.1 : 1.45}
            strokeDasharray="4 3"
            markerEnd="url(#arrow-green)"
          />

          {/* Privilege boundary dashed line (Row B: y=459, cleanly below Row A pills y=437) */}
          <line
            x1={10}
            y1={459}
            x2={912}
            y2={459}
            stroke="#8A887F"
            strokeWidth={1.3}
            strokeDasharray="5 4"
          />

          <path
            d={EDGE_PATHS['virtio-kernel']}
            fill="none"
            stroke={edgeStroke('virtio-kernel')}
            strokeWidth={edgeWidth('virtio-kernel')}
            markerEnd={edgeMarker('virtio-kernel')}
          />
          <path
            d={EDGE_PATHS['uartd-kernel']}
            fill="none"
            stroke={edgeStroke('uartd-kernel')}
            strokeWidth={edgeWidth('uartd-kernel')}
            markerEnd={edgeMarker('uartd-kernel')}
          />
          <path
            d={EDGE_PATHS['timerd-kernel']}
            fill="none"
            stroke={edgeStroke('timerd-kernel')}
            strokeWidth={edgeWidth('timerd-kernel')}
            markerEnd={edgeMarker('timerd-kernel')}
          />

          {/* ====== Staged Hop-by-Hop Architectural Relay Overlay ====== */}
          {isRelaying && relayAnim && (
            <g pointerEvents="none">
              {activeHops.slice(0, relayAnim.hopIndex).map((h, i) => {
                const d = EDGE_PATHS[h.edge];
                if (!d) return null;
                return (
                  <path
                    key={`trail-${i}-${h.edge}-${h.direction}`}
                    d={d}
                    fill="none"
                    stroke={hopStrokeColor(h)}
                    strokeWidth={2.5}
                    strokeOpacity={0.3}
                    strokeDasharray={h.kind === 'notify' ? '4 3' : undefined}
                    strokeLinecap="round"
                  />
                );
              })}

              {currentHop && EDGE_PATHS[currentHop.edge] && (
                <path
                  d={EDGE_PATHS[currentHop.edge]}
                  fill="none"
                  stroke={hopStrokeColor(currentHop)}
                  strokeWidth={3.4}
                  strokeOpacity={0.92}
                  strokeDasharray={currentHop.kind === 'notify' ? '5 3' : undefined}
                  strokeLinecap="round"
                />
              )}

              {currentHop && packetPos && (
                <g>
                  <circle
                    cx={packetPos.x}
                    cy={packetPos.y}
                    r={8}
                    fill={hopStrokeColor(currentHop)}
                    fillOpacity={0.22}
                  />
                  <circle
                    cx={packetPos.x}
                    cy={packetPos.y}
                    r={4.4}
                    fill={hopStrokeColor(currentHop)}
                    stroke="#FFFFFF"
                    strokeWidth={1.3}
                  />
                </g>
              )}
            </g>
          )}

          {/* ====== Instant Causal Fault / Recovery / Keystroke Pulses ====== */}
          {instantPulses.map((pulse) =>
            pulse.edges.map((edgeId) => {
              const d = EDGE_PATHS[edgeId];
              if (!d) return null;
              return (
                <path
                  key={`${pulse.id}-${edgeId}`}
                  d={d}
                  className="edge-pulse"
                  stroke={pulseStrokeColor(pulse.kind)}
                />
              );
            })
          )}

          {/* ====== Protocol & Isolation Pills (verified zero-collision coordinates) ====== */}
          {/* Tier 0 horizontal corridor: sh -> init */}
          {pillBadge(596, 35, 60, 'srvd 只读', pillToneFor(['sh-init']), 16)}

          {/* Gap 1->2 (y=100): zero overlap across all 4 pills & lines */}
          {pillBadge(
            290,
            100,
            156,
            'ipc_call · vfs_abi (FD/挂载)',
            pillToneFor(['sh-vfsd'])
          )}
          {pillBadge(
            536,
            100,
            142,
            'pm_abi · fork/exec/ps',
            pillToneFor(['sh-procd'])
          )}
          {pillBadge(
            718,
            100,
            94,
            'pm_abi · sh/wait',
            pillToneFor(['init-procd'])
          )}
          {pillBadge(
            816,
            100,
            82,
            'CAP_N 门铃 ↑',
            pillToneFor(['procd-init'], 'emerald')
          )}

          {/* Tier 105 -> Tier 110 corridor badge above arrow */}
          {pillBadge(596, 143, 60, 'T105→110', pillToneFor(['procd-vfsd']), 16)}

          {/* Gap 2->3 (y=208) */}
          {pillBadge(
            317,
            208,
            162,
            'fs_abi (FS_OP_* · nlookup)',
            pillToneFor(['vfsd-ext2d', 'vfsd-xv6fsd', 'vfsd-fat32d'])
          )}
          {pillBadge(
            540,
            208,
            142,
            'console_abi · AsyncCall',
            pillToneFor(['vfsd-consoled'])
          )}

          {/* Gap 3->4 (y=325) */}
          {pillBadge(187, 325, 76, 'Slice: XV6', pillToneFor(['xv6fsd-virtio']))}
          {pillBadge(317, 325, 80, 'Slice: EXT2', pillToneFor(['ext2d-virtio']))}
          {pillBadge(447, 325, 86, 'Slice: FAT32', pillToneFor(['fat32d-virtio']))}
          {pillBadge(642, 325, 94, 'CAP_N RX/TX ↑', pillToneFor(['uartd-consoled'], 'emerald'))}
          {pillBadge(776, 325, 102, 'timer_abi · 叶子', pillToneFor(['upper-timerd', 'sh-timerd']))}

          {/* Row A (y=437): Privilege-crossing pills cleanly below Lane 4 (y=424) */}
          {pillBadge(
            206,
            437,
            164,
            'dev_map · pmem · DMA 静默 ✓',
            pillToneFor(['virtio-kernel'])
          )}
          {pillBadge(
            604,
            437,
            118,
            'dev_map · UART0_IRQ',
            pillToneFor(['uartd-kernel'])
          )}
          {pillBadge(
            776,
            437,
            104,
            'SYS_timer_ctl',
            pillToneFor(['timerd-kernel'])
          )}

          {/* Row B (y=459): Privilege boundary centered pill with generous padding */}
          <g>
            <rect
              x={260}
              y={449.5}
              width={326}
              height={19}
              rx={9.5}
              fill="#F7F6F2"
              stroke="#3A3934"
              strokeWidth={1.1}
            />
            <text
              x={423}
              y={462.5}
              textAnchor="middle"
              fontSize={9.6}
              fontWeight={700}
              fill="#1A1A18"
            >
              ▲ 用户态独立进程 · 特权边界 (IPC / 设备 / 中断) · 内核 TCB ▼
            </text>
          </g>

          {/* ====== Service Cards (12 Selectable Nodes) ====== */}

          {/* Tier 0: Shell card */}
          <g
            className={`topo-node ${nodeStatusClass('sh')}`}
            onClick={() => onSelectNode('sh')}
          >
            <rect
              className="topo-card-bg"
              x={126}
              y={18}
              width={434}
              height={58}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={143} cy={38} r={4} fill={snapshot?.shPid ? '#22C55E' : '#A8A69E'} />
            <text x={155} y={42} fontSize={12.8} fontWeight={700} fill="#1A1A18">
              用户态 Shell 与应用工具
            </text>
            {snapshot?.shVerified && snapshot.shPrevPid && snapshot.shPid ? (
              <g>
                <rect
                  x={328}
                  y={28}
                  width={108}
                  height={18}
                  rx={5}
                  fill="#FFF3EB"
                  stroke="#F3A67C"
                />
                <text
                  x={382}
                  y={40.5}
                  textAnchor="middle"
                  fontFamily="var(--font-mono)"
                  fontSize={9.2}
                  fontWeight={700}
                  fill="#EA580C"
                >
                  PID {snapshot.shPrevPid} → {snapshot.shPid}
                </text>
              </g>
            ) : null}
            <text
              x={548}
              y={41}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={10.8}
              fill="#7D7B73"
            >
              sh · pid {snapshot?.shPid ?? '…'}
            </text>
            <text x={155} y={62} fontFamily="var(--font-mono)" fontSize={9.8} fill="#6B6962">
              4 枚 CAP_W: vfsd · procd · timerd · srvd(只读) · ps · ipcdemo
            </text>
          </g>

          {/* Tier 0: init */}
          <g
            className={`topo-node ${nodeStatusClass('init')}`}
            onClick={() => onSelectNode('init')}
          >
            <rect
              className="topo-card-bg"
              x={632}
              y={18}
              width={220}
              height={58}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={646} cy={38} r={4} fill="#1A1A18" />
            <text
              x={658}
              y={42}
              fontFamily="var(--font-mono)"
              fontSize={12.8}
              fontWeight={700}
              fill="#1A1A18"
            >
              init
            </text>
            <text
              x={842}
              y={41}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={10.2}
              fontWeight={600}
              fill={svc('init')?.verified ? '#15803D' : '#585751'}
            >
              {svc('init')?.verified ? 'PID 1 · 防杀 ✓' : 'PID 1 · 防杀'}
            </text>
            <text x={658} y={62} fontSize={9.6} fill="#6B6962">
              9 服务 CPIO · proc_reap · srvd
            </text>
          </g>

          {/* Tier 110: vfsd */}
          <g
            className={`topo-node ${nodeStatusClass('vfsd')}`}
            onClick={() => onSelectNode('vfsd')}
          >
            <rect
              className="topo-card-bg"
              x={126}
              y={124}
              width={434}
              height={58}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={143} cy={144} r={4} fill={ledColor(svc('vfsd')?.status)} />
            <text
              x={155}
              y={148}
              fontFamily="var(--font-mono)"
              fontSize={13}
              fontWeight={700}
              fill="#1A1A18"
            >
              vfsd
            </text>
            <text
              x={198}
              y={148}
              fontFamily="var(--font-mono)"
              fontSize={10.5}
              fill="#6B6962"
            >
              {svc('vfsd')?.status === 'fused'
                ? '端点已熔断'
                : `pid ${svc('vfsd')?.pid ?? '…'} · T110`}
            </text>
            {svc('vfsd')?.verified && svc('vfsd')?.prevPid && svc('vfsd')?.pid && (
              <g>
                <rect
                  x={302}
                  y={134}
                  width={106}
                  height={18}
                  rx={5}
                  fill="#FFF3EB"
                  stroke="#F3A67C"
                />
                <text
                  x={355}
                  y={146.5}
                  textAnchor="middle"
                  fontFamily="var(--font-mono)"
                  fontSize={9.2}
                  fontWeight={700}
                  fill="#EA580C"
                >
                  PID {svc('vfsd')?.prevPid} → {svc('vfsd')?.pid}
                </text>
              </g>
            )}
            <text
              x={548}
              y={147}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={10}
              fill="#7D7B73"
            >
              Gen {(svc('vfsd')?.restartCount ?? 0) + 1} · 零 procd 能力
            </text>
            <text x={155} y={168} fontSize={9.8} fill="#585751">
              4K 页池 FD/管道 · 统一异步事务重挂 · AsyncCall · ETXTBSY 互斥
            </text>
          </g>

          {/* Tier 105: procd (user-space TCB) */}
          <g
            className={`topo-node ${nodeStatusClass('procd')}`}
            onClick={() => onSelectNode('procd')}
          >
            <rect
              className="topo-card-bg"
              x={632}
              y={124}
              width={220}
              height={58}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={646} cy={144} r={4} fill={ledColor(svc('procd')?.status)} />
            <text
              x={658}
              y={148}
              fontFamily="var(--font-mono)"
              fontSize={12.8}
              fontWeight={700}
              fill="#1A1A18"
            >
              procd
            </text>
            <text
              x={842}
              y={147}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={10}
              fontWeight={600}
              fill={svc('procd')?.verified ? '#15803D' : '#585751'}
            >
              {svc('procd')?.verified
                ? `#${svc('procd')?.pid ?? '?'} · 防杀 ✓`
                : `#${svc('procd')?.pid ?? '…'} · T105 TCB`}
            </text>
            <text x={658} y={168} fontSize={9.6} fill="#585751">
              进程树 · FROZEN 装配 · 流式 ELF64
            </text>
          </g>

          {/* Tier 120: xv6fsd */}
          <g
            className={`topo-node ${nodeStatusClass('xv6fsd')}`}
            onClick={() => onSelectNode('xv6fsd')}
          >
            <rect
              className="topo-card-bg"
              x={126}
              y={234}
              width={122}
              height={66}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={138} cy={251} r={3.5} fill={ledColor(svc('xv6fsd')?.status)} />
            <text
              x={147}
              y={255}
              fontFamily="var(--font-mono)"
              fontSize={11.5}
              fontWeight={700}
              fill="#1A1A18"
            >
              xv6fsd
            </text>
            <text
              x={240}
              y={254}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={9.4}
              fontWeight={svc('xv6fsd')?.verified ? 700 : 400}
              fill={pidLabelFill('xv6fsd')}
            >
              {shortPidLabel('xv6fsd')}
            </text>
            {hasPidTransition('xv6fsd') ? (
              <g>
                <rect
                  x={134}
                  y={261}
                  width={106}
                  height={16}
                  rx={4.5}
                  fill="#FFF3EB"
                  stroke="#F3A67C"
                />
                <text
                  x={187}
                  y={272}
                  textAnchor="middle"
                  fontFamily="var(--font-mono)"
                  fontSize={8.8}
                  fontWeight={700}
                  fill="#EA580C"
                >
                  PID {svc('xv6fsd')?.prevPid} → {svc('xv6fsd')?.pid}
                </text>
              </g>
            ) : (
              <text x={138} y={273} fontSize={9.8} fill="#585751">
                根卷 · WAL 日志
              </text>
            )}
            <text x={138} y={291} fontFamily="var(--font-mono)" fontSize={9.3} fill="#7D7B73">
              128b bcache · /
            </text>
          </g>

          {/* Tier 120: ext2d */}
          <g
            className={`topo-node ${nodeStatusClass('ext2d')}`}
            onClick={() => onSelectNode('ext2d')}
          >
            <rect
              className="topo-card-bg"
              x={256}
              y={234}
              width={122}
              height={66}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={268} cy={251} r={3.5} fill={ledColor(svc('ext2d')?.status)} />
            <text
              x={277}
              y={255}
              fontFamily="var(--font-mono)"
              fontSize={11.5}
              fontWeight={700}
              fill="#1A1A18"
            >
              ext2d
            </text>
            <text
              x={370}
              y={254}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={9.4}
              fontWeight={svc('ext2d')?.verified ? 700 : 400}
              fill={pidLabelFill('ext2d')}
            >
              {shortPidLabel('ext2d')}
            </text>
            {hasPidTransition('ext2d') ? (
              <g>
                <rect
                  x={264}
                  y={261}
                  width={106}
                  height={16}
                  rx={4.5}
                  fill="#FFF3EB"
                  stroke="#F3A67C"
                />
                <text
                  x={317}
                  y={272}
                  textAnchor="middle"
                  fontFamily="var(--font-mono)"
                  fontSize={8.8}
                  fontWeight={700}
                  fill="#EA580C"
                >
                  PID {svc('ext2d')?.prevPid} → {svc('ext2d')?.pid}
                </text>
              </g>
            ) : (
              <text x={268} y={273} fontSize={9.8} fill="#585751">
                ext2 · s_state fsck
              </text>
            )}
            <text
              x={268}
              y={291}
              fontFamily="var(--font-mono)"
              fontSize={9.3}
              fill={ext2Mounted ? '#15803D' : '#7D7B73'}
            >
              /mnt · {ext2Mounted ? '已挂载' : '未挂载'}
            </text>
          </g>

          {/* Tier 120: fat32d */}
          <g
            className={`topo-node ${nodeStatusClass('fat32d')}`}
            onClick={() => onSelectNode('fat32d')}
          >
            <rect
              className="topo-card-bg"
              x={386}
              y={234}
              width={122}
              height={66}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={398} cy={251} r={3.5} fill={ledColor(svc('fat32d')?.status)} />
            <text
              x={407}
              y={255}
              fontFamily="var(--font-mono)"
              fontSize={11.5}
              fontWeight={700}
              fill="#1A1A18"
            >
              fat32d
            </text>
            <text
              x={500}
              y={254}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={9.4}
              fontWeight={svc('fat32d')?.verified ? 700 : 400}
              fill={pidLabelFill('fat32d')}
            >
              {shortPidLabel('fat32d')}
            </text>
            {hasPidTransition('fat32d') ? (
              <g>
                <rect
                  x={394}
                  y={261}
                  width={106}
                  height={16}
                  rx={4.5}
                  fill="#FFF3EB"
                  stroke="#F3A67C"
                />
                <text
                  x={447}
                  y={272}
                  textAnchor="middle"
                  fontFamily="var(--font-mono)"
                  fontSize={8.8}
                  fontWeight={700}
                  fill="#EA580C"
                >
                  PID {svc('fat32d')?.prevPid} → {svc('fat32d')?.pid}
                </text>
              </g>
            ) : (
              <text x={398} y={273} fontSize={9.8} fill="#585751">
                FAT32 · LFN 长名
              </text>
            )}
            <text
              x={398}
              y={291}
              fontFamily="var(--font-mono)"
              fontSize={9.3}
              fill={fatMounted ? '#15803D' : '#7D7B73'}
            >
              /fat · {fatMounted ? '已挂载' : '未挂载'}
            </text>
          </g>

          {/* Tier 120: consoled */}
          <g
            className={`topo-node ${nodeStatusClass('consoled')}`}
            onClick={() => onSelectNode('consoled')}
          >
            <rect
              className="topo-card-bg"
              x={520}
              y={234}
              width={168}
              height={66}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={534} cy={253} r={3.6} fill={ledColor(svc('consoled')?.status)} />
            <text
              x={544}
              y={257}
              fontFamily="var(--font-mono)"
              fontSize={11.8}
              fontWeight={700}
              fill="#1A1A18"
            >
              consoled
            </text>
            <text
              x={678}
              y={256}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={9.2}
              fontWeight={svc('consoled')?.verified ? 700 : 400}
              fill={pidLabelFill('consoled')}
            >
              {pidLabel('consoled')}
            </text>
            <text x={534} y={274} fontSize={10} fill="#585751">
              行规程 (零硬件特权)
            </text>
            <text x={534} y={289} fontSize={9.6} fill="#7D7B73">
              对 vfsd 零反向能力
            </text>
          </g>

          {/* Tier 130: virtio_diskd */}
          <g
            className={`topo-node ${nodeStatusClass('virtio_diskd')}`}
            onClick={() => onSelectNode('virtio_diskd')}
          >
            <rect
              className="topo-card-bg"
              x={126}
              y={352}
              width={382}
              height={66}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={142} cy={373} r={4} fill={ledColor(virtioSvc?.status)} />
            <text
              x={154}
              y={378}
              fontFamily="var(--font-mono)"
              fontSize={12.8}
              fontWeight={700}
              fill="#1A1A18"
            >
              virtio_diskd
            </text>
            {virtioSvc?.verified && virtioSvc.prevPid && virtioSvc.pid ? (
              <g>
                <rect
                  x={252}
                  y={363}
                  width={106}
                  height={18}
                  rx={5}
                  fill="#FFF3EB"
                  stroke="#F3A67C"
                />
                <text
                  x={305}
                  y={375.5}
                  textAnchor="middle"
                  fontFamily="var(--font-mono)"
                  fontSize={9.2}
                  fontWeight={700}
                  fill="#EA580C"
                >
                  PID {virtioSvc.prevPid} → {virtioSvc.pid}
                </text>
              </g>
            ) : (
              <text
                x={256}
                y={377}
                fontFamily="var(--font-mono)"
                fontSize={10.2}
                fill="#7D7B73"
              >
                {pidLabel('virtio_diskd')}
              </text>
            )}
            <text
              x={498}
              y={376}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={9.8}
              fontWeight={600}
              fill={
                virtioSvc?.status === 'fused'
                  ? '#DC2626'
                  : virtioSvc?.verified
                    ? '#15803D'
                    : '#7D7B73'
              }
            >
              {virtioSvc?.status === 'fused'
                ? '端点已熔断'
                : virtioSvc?.verified
                  ? 'DMA 静默自愈 ✓'
                  : profile.blkBus}
            </text>
            <text x={154} y={399} fontSize={9.6} fill="#585751">
              {profile.virtioSubtitle}
            </text>
          </g>

          {/* Tier 130: uartd */}
          <g
            className={`topo-node ${nodeStatusClass('uartd')}`}
            onClick={() => onSelectNode('uartd')}
          >
            <rect
              className="topo-card-bg"
              x={520}
              y={352}
              width={168}
              height={66}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={534} cy={373} r={3.6} fill={ledColor(svc('uartd')?.status)} />
            <text
              x={544}
              y={377}
              fontFamily="var(--font-mono)"
              fontSize={12}
              fontWeight={700}
              fill="#1A1A18"
            >
              uartd
            </text>
            <text
              x={678}
              y={376}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={9.2}
              fontWeight={svc('uartd')?.verified ? 700 : 400}
              fill={pidLabelFill('uartd')}
            >
              {pidLabel('uartd')}
            </text>
            <text x={534} y={393} fontSize={10} fill="#585751">
              16550A 独占串口
            </text>
            <text x={534} y={408} fontFamily="var(--font-mono)" fontSize={9.6} fill="#7D7B73">
              dev_map · 4K TX 缓冲
            </text>
          </g>

          {/* Tier 135: timerd */}
          <g
            className={`topo-node ${nodeStatusClass('timerd')}`}
            onClick={() => onSelectNode('timerd')}
          >
            <rect
              className="topo-card-bg"
              x={698}
              y={352}
              width={154}
              height={66}
              rx={8}
              fill="#FFFFFF"
              stroke="#D4D2C9"
              strokeWidth={1.2}
            />
            <circle cx={712} cy={373} r={3.6} fill={ledColor(svc('timerd')?.status)} />
            <text
              x={722}
              y={377}
              fontFamily="var(--font-mono)"
              fontSize={11.8}
              fontWeight={700}
              fill="#1A1A18"
            >
              timerd
            </text>
            <text
              x={842}
              y={376}
              textAnchor="end"
              fontFamily="var(--font-mono)"
              fontSize={9.2}
              fontWeight={svc('timerd')?.verified ? 700 : 400}
              fill={pidLabelFill('timerd')}
            >
              {pidLabel('timerd')}
            </text>
            <text x={712} y={393} fontSize={10} fill="#585751">
              叶子定时器 (T135)
            </text>
            <text x={712} y={408} fontFamily="var(--font-mono)" fontSize={9.4} fill="#7D7B73">
              最小堆 · 0-tick 自愈
            </text>
          </g>

          {/* ====== Bottom Dark Kernel TCB Bar ====== */}
          <g
            className={`topo-node ${nodeStatusClass('kernel')}`}
            onClick={() => onSelectNode('kernel')}
            style={{ cursor: 'pointer' }}
          >
            <rect
              x={10}
              y={474}
              width={902}
              height={62}
              rx={10}
              fill="#1A1A18"
              stroke={
                selectedNode === 'kernel'
                  ? '#EA580C'
                  : activeRelayNodes.has('kernel')
                    ? '#F97316'
                    : 'transparent'
              }
              strokeWidth={
                selectedNode === 'kernel' || activeRelayNodes.has('kernel') ? 2.2 : 0
              }
            />
            <text x={28} y={500} fontSize={13} fontWeight={700} fill="#F5F4EF">
              {profile.kernelBanner}
            </text>
            <text x={28} y={520} fontSize={10.2} fill="#A7A59D">
              进程调度 · COW 虚存 · 纯 IPC + kpool · proc_priv 门控 · dev_map/dev_ctl · pmem DMA 静默 · SYS_timer_ctl
            </text>

            {(() => {
              const archElf = kernelMetrics?.elf[arch];
              const src = kernelMetrics?.source;
              const violations = archElf?.symbolGate.violations.length ?? 0;
              const hasViolation = Boolean(archElf?.available && violations > 0);
              const line1 = !kernelMetrics
                ? '实读 ELF .text…'
                : archElf?.available && archElf.textBytes !== null
                  ? `.text ${formatKib(archElf.textBytes)} (${formatSignedPct(archElf.deltaPct ?? 0)})`
                  : 'ELF 尚未构建';
              const symUnchecked = Boolean(
                archElf?.available && archElf.symbolGate.rulesChecked < archElf.symbolGate.rulesTotal
              );
              const line2 = !kernelMetrics
                ? '正在扫描 src/kernel'
                : archElf?.available
                  ? symUnchecked
                    ? 'ELF 缺少 .symtab · 符号门禁未检'
                    : `禁用符号 ${violations} 残留 · ${archElf.symbolGate.rulesChecked}/${archElf.symbolGate.rulesTotal} 门禁`
                  : `内核源码 ${src?.lines.toLocaleString('en-US') ?? '—'} LOC · ${src?.files ?? 0} 文件`;
              const line1Fill = !kernelMetrics
                ? '#D1D5DB'
                : hasViolation
                  ? '#F87171'
                  : archElf?.available
                    ? symUnchecked
                      ? '#FBBF24'
                      : '#4ADE80'
                    : '#FBBF24';
              const line2Fill = hasViolation ? '#FCA5A5' : '#B7C2B6';
              const pillStroke = hasViolation ? '#991B1B' : '#364135';
              const tooltipText =
                kernelMetrics && archElf?.available && archElf.textBytes !== null
                  ? `实读 ${archElf.elfPath}：.text ${archElf.textBytes.toLocaleString('en-US')} B` +
                    `${archElf.rodataBytes !== null ? ` · .rodata ${formatKib(archElf.rodataBytes)}` : ''}` +
                    `${archElf.bssBytes !== null ? ` · .bss ${formatKib(archElf.bssBytes)}` : ''}` +
                    ` · 实检 ${archElf.symbolGate.definedSymbols} 符号 (${violations} 违规)` +
                    ` · 纯内核源码 ${kernelMetrics.source.lines.toLocaleString('en-US')} LOC (${kernelMetrics.source.files} 文件)`
                  : archElf?.error ?? '正在读取磁盘内核 ELF 与源码 LOC';
              return (
                <g>
                  <title>{tooltipText}</title>
                  <rect
                    x={686}
                    y={485}
                    width={210}
                    height={40}
                    rx={7}
                    fill="#242722"
                    stroke={pillStroke}
                  />
                  <text
                    x={791}
                    y={502}
                    textAnchor="middle"
                    fontFamily="var(--font-mono)"
                    fontSize={11.5}
                    fontWeight={700}
                    fill={line1Fill}
                  >
                    {line1}
                  </text>
                  <text
                    x={791}
                    y={517}
                    textAnchor="middle"
                    fontFamily="var(--font-mono)"
                    fontSize={9.5}
                    fill={line2Fill}
                  >
                    {line2}
                  </text>
                </g>
              );
            })()}
          </g>

          {/* Step 8 exact stair-step spotlight: strictly encloses the 8 restartable services
              while cleanly excluding surviving TCB nodes (init + procd) and keeping the right
              init supervision bus (x=873) completely unobstructed */}
          {activeGuideSpotlight === 'topo-avalanche-zone' && (
            <g pointerEvents="none">
              <path
                d="M 130 119 L 554 119 Q 564 119 564 129 L 564 178 Q 564 188 574 188 L 683 188 Q 693 188 693 198 L 693 336 Q 693 346 703 346 L 847 346 Q 857 346 857 356 L 857 413 Q 857 423 847 423 L 130 423 Q 120 423 120 413 L 120 129 Q 120 119 130 119 Z"
                fill="rgba(234, 88, 12, 0.035)"
                stroke="rgba(234, 88, 12, 0.24)"
                strokeWidth={5.5}
                strokeLinejoin="round"
              />
              <path
                d="M 130 119 L 554 119 Q 564 119 564 129 L 564 178 Q 564 188 574 188 L 683 188 Q 693 188 693 198 L 693 336 Q 693 346 703 346 L 847 346 Q 857 346 857 356 L 857 413 Q 857 423 847 423 L 130 423 Q 120 423 120 413 L 120 129 Q 120 119 130 119 Z"
                fill="none"
                stroke="#EA580C"
                strokeWidth={1.85}
                strokeLinejoin="round"
              />
              {/* Beacon parked in open bay between procd (y=182) and consoled/timerd portal (y=234/242) */}
              <g>
                <rect
                  x={614}
                  y={201}
                  width={244}
                  height={21}
                  rx={10.5}
                  fill="#1A1A18"
                  stroke="rgba(255, 255, 255, 0.9)"
                  strokeWidth={1}
                />
                <circle cx={625} cy={211.5} r={3.1} fill="#EA580C" />
                <text
                  x={633}
                  y={215}
                  fontFamily="var(--font-mono)"
                  fontSize={9.1}
                  fontWeight={700}
                  fill="#FFFFFF"
                >
                  08 · 8 可重启服务重建 (init+procd 幸存)
                </text>
              </g>
            </g>
          )}

          {/* Transparent SVG bounding anchors for symmetric, non-clipping GuideSpotlight tracking */}
          <g pointerEvents="none">
            <rect data-guide-target="topo-dag" x={10} y={10} width={902} height={414} fill="transparent" />
            <rect data-guide-target="topo-fs-tier" x={122} y={230} width={390} height={106} fill="transparent" />
            <rect data-guide-target="topo-ext2d" x={254} y={232} width={126} height={70} fill="transparent" />
            <rect data-guide-target="topo-dma-zone" x={122} y={348} width={390} height={100} fill="transparent" />
            <rect data-guide-target="topo-init-vfsd" x={122} y={13} width={734} height={173} fill="transparent" />
            <rect data-guide-target="topo-avalanche-zone" x={120} y={119} width={737} height={304} fill="transparent" />
          </g>
        </svg>
      </div>
    </div>
  );
}
