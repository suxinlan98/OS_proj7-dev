// SPDX-License-Identifier: BSD-2-Clause
// Shared wire types between the Node.js QEMU bridge server and React console UI.

// ---- Architecture & SMP Config ----

export type Arch = 'riscv' | 'loongarch';

export const ALLOWED_CPU_COUNTS = [1, 2, 3, 4, 6, 8] as const;
export const MIN_CPU_COUNT = 1;
export const MAX_CPU_COUNT = 8;
export const DEFAULT_CPU_COUNT = 3;

// ---- Service & Topology State ----

export type ServiceId =
  | 'init'
  | 'procd'
  | 'timerd'
  | 'uartd'
  | 'consoled'
  | 'virtio_diskd'
  | 'xv6fsd'
  | 'ext2d'
  | 'fat32d'
  | 'vfsd';

export type SelectableNodeId = ServiceId | 'sh' | 'kernel';

// 'protected' = unkillable TCB (init, procd); 'fused' = crash-loop breaker closed endpoint.
export type ServiceStatus =
  | 'booting'
  | 'healthy'
  | 'recovering'
  | 'fused'
  | 'protected';

export interface ServiceState {
  id: ServiceId;
  pid: number | null;
  prevPid: number | null;
  procState: string;
  status: ServiceStatus;
  restartCount: number;
  lastRecoveryMs: number | null;
  lastEventAt: number | null;
  verified: boolean;
}

// ---- Volumes & Offline fsck ----

export type VolumeId = 'xv6' | 'ext2' | 'fat32';

export interface FsckResult {
  volume: VolumeId;
  ok: boolean;
  repaired: number;
  mountedRejected: boolean;
  raw: string;
  at: number;
}

export interface VolumeState {
  id: VolumeId;
  label: string;
  fstype: 'xv6' | 'ext2' | 'fat32';
  mountPoint: '/' | '/mnt' | '/fat';
  dev: 1 | 2 | 3;
  service: 'xv6fsd' | 'ext2d' | 'fat32d';
  mounted: boolean;
  lastFsck: FsckResult | null;
}

// ---- Topology Relay Pulses ----

export type PulseKind = 'sync' | 'notify' | 'dead' | 'dma' | 'init';

export interface PulseHop {
  edge: string;
  direction: 'down' | 'up';
  /** When true, animate packet from SVG path end back toward path start. */
  reversePath?: boolean;
  kind: PulseKind;
  fromNode: SelectableNodeId;
  toNode: SelectableNodeId;
  protocol: string;
  isolation: string;
}

export interface PulseEvent {
  id: string;
  edges: string[];
  kind: PulseKind;
  label?: string;
  command?: string;
  hops?: PulseHop[];
  ts: number;
}

// ---- Session Snapshot, Filesystem & Fault Results ----

export interface SessionSnapshot {
  sessionId: string;
  arch: Arch;
  cpus: number;
  ready: boolean;
  busy: boolean;
  busyLabel: string | null;
  bootMs: number | null;
  shPid: number | null;
  shPrevPid: number | null;
  shRecoveryMs: number | null;
  shRestartCount: number;
  shVerified: boolean;
  services: Record<ServiceId, ServiceState>;
  volumes: Record<VolumeId, VolumeState>;
  bootedAt: number;
}

export interface FsEntry {
  name: string;
  path: string;
  type: 'dir' | 'file' | 'device';
  ino: number;
  size: number;
}

export interface KillResult {
  service: ServiceId | 'sh';
  outcome: 'restarted' | 'protected' | 'fused' | 'error';
  oldPid: number | null;
  newPid: number | null;
  recoveryMs: number | null;
  message: string;
  raw: string;
}

export interface CrashLoopResult {
  service: ServiceId;
  fused: boolean;
  attempts: number;
  pids: number[];
  elapsedMs: number;
  message: string;
  raw: string;
}

export interface AvalancheServiceDelta {
  service: Exclude<ServiceId, 'init' | 'procd'>;
  oldPid: number | null;
  newPid: number | null;
  status: ServiceStatus;
}

export interface AvalancheResult {
  command: string;
  killedCount: number;
  recoveredCount: number;
  elapsedMs: number;
  oldShPid: number | null;
  newShPid: number | null;
  services: AvalancheServiceDelta[];
  message: string;
  raw: string;
}

// ---- Benchmarks, Invariants & IPC Lab ----

export interface BenchResult {
  volume: VolumeId;
  path: string;
  iters: number;
  sizeKb: number;
  writeTicks: number;
  readTicks: number;
  wallMs: number;
  arch: Arch;
  raw: string;
  at: number;
}

export type InvariantTestId =
  | 'ipctest'
  | 'svcrecovertest'
  | 'fscktest'
  | 'dvmmap_pmem';

export interface InvariantResult {
  id: InvariantTestId;
  passed: boolean;
  wallMs: number;
  summary: string;
  raw: string;
  at: number;
}

export type IpcLabCaseId = 'badge' | 'topo' | 'grant' | 'async' | 'bench';

export interface IpcLabActor {
  role: string;
  pid: number;
  tier?: number;
}

export interface IpcLabCheck {
  id: string;
  op: string;
  rc: number;
  expect: number;
  ok: boolean;
  detail: string;
}

export interface IpcLabMetric {
  key: string;
  label: string;
  ticks: number;
  wallMs: number;
  count?: number;
  extra?: Record<string, string>;
}

export interface IpcLabCaseResult {
  id: IpcLabCaseId;
  arch: Arch;
  passed: boolean;
  ticks: number;
  wallMs: number;
  actors: IpcLabActor[];
  checks: IpcLabCheck[];
  metrics: IpcLabMetric[];
  raw: string;
  at: number;
}

// ---- Source Viewer & Live Kernel Metrics ----

export interface SourceResponse {
  path: string;
  totalLines: number;
  startLine: number;
  endLine: number;
  highlightStart?: number;
  highlightEnd?: number;
  lines: Array<{ line: number; text: string }>;
}

export interface KernelSourceSubsystemStat {
  name: string;
  files: number;
  lines: number;
}

export interface KernelSourceMetrics {
  files: number;
  lines: number;
  headerFiles: number;
  headerLines: number;
  baselineCommit: string;
  baselineFiles: number;
  baselineLines: number;
  deltaLines: number;
  deltaPct: number;
  subsystems: KernelSourceSubsystemStat[];
}

export interface KernelElfSymbolViolation {
  category: string;
  symbol: string;
}

export interface KernelElfSymbolGate {
  rulesChecked: number;
  rulesTotal: number;
  definedSymbols: number;
  violations: KernelElfSymbolViolation[];
  passed: boolean;
}

export interface KernelArchElfMetrics {
  arch: Arch;
  elfPath: string;
  available: boolean;
  error?: string;
  mtimeMs: number | null;
  textBytes: number | null;
  rodataBytes: number | null;
  dataBytes: number | null;
  bssBytes: number | null;
  baselineTextBytes: number;
  deltaBytes: number | null;
  deltaPct: number | null;
  symbolGate: KernelElfSymbolGate;
}

export interface KernelMetrics {
  measuredAt: number;
  baselineCommit: string;
  source: KernelSourceMetrics;
  elf: Record<Arch, KernelArchElfMetrics>;
}

// ---- WebSocket Wire Protocol ----

export type ServerWsMessage =
  | { type: 'snapshot'; snapshot: SessionSnapshot }
  | { type: 'metrics'; metrics: KernelMetrics }
  | { type: 'terminal'; data: string }
  | { type: 'terminal_history'; data: string }
  | { type: 'terminal_reset'; arch: Arch; reason: string }
  | { type: 'pulse'; pulse: PulseEvent }
  | {
      type: 'recovery_step';
      service: ServiceId;
      stepIndex: number;
      totalSteps: number;
      label: string;
    }
  | {
      type: 'service_event';
      event: 'restarted' | 'fused' | 'protected' | 'sh_started';
      service: ServiceId | 'sh';
      oldPid: number | null;
      newPid: number | null;
      recoveryMs: number | null;
      raw: string;
    }
  | {
      type: 'avalanche_event';
      phase: 'started' | 'recovered';
      killedCount: number;
      recoveredCount: number;
      elapsedMs: number | null;
      command: string;
    }
  | {
      type: 'toast';
      level: 'info' | 'success' | 'warn' | 'error';
      text: string;
    };

export type ClientWsMessage =
  | { type: 'stdin'; data: string }
  | { type: 'ctrl_p' };
