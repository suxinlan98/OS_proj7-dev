// SPDX-License-Identifier: BSD-2-Clause
// Zero-polling, event-driven parser for live xv6 QEMU UART serial output.

import type {
  Arch,
  FsEntry,
  InvariantTestId,
  IpcLabActor,
  IpcLabCaseId,
  IpcLabCaseResult,
  IpcLabCheck,
  IpcLabMetric,
  PulseHop,
  PulseKind,
  ServiceId,
  VolumeId,
} from '../shared/protocol.js';

const SERVICE_ID_SET = new Set<string>([
  'init',
  'procd',
  'timerd',
  'uartd',
  'consoled',
  'virtio_diskd',
  'xv6fsd',
  'ext2d',
  'fat32d',
  'vfsd',
]);

export function isServiceId(name: string): name is ServiceId {
  return SERVICE_ID_SET.has(name);
}

export type TelemetryEvent =
  | { kind: 'service_restarted'; service: ServiceId; pid: number; raw: string }
  | {
      kind: 'service_fused';
      service: ServiceId;
      reason: 'crash_loop' | 'failed';
      raw: string;
    }
  | { kind: 'sh_started'; raw: string }
  | { kind: 'procdump_row'; pid: number; procState: string; name: string }
  | { kind: 'mount'; fstype: VolumeId; mountPoint: string; dev: number; raw: string }
  | { kind: 'umount'; mountPoint: string; raw: string }
  | {
      kind: 'fsck_clean';
      fstype: 'ext2' | 'fat32';
      dev: number;
      repaired: number;
      raw: string;
    }
  | { kind: 'fsck_failed'; raw: string }
  | { kind: 'vfsbench_write'; iters: number; bytes: number; ticks: number }
  | { kind: 'vfsbench_read'; iters: number; bytes: number; ticks: number };

// Unanchored /g patterns catch init logs printed mid-line without a preceding newline.
const RE_RESTARTED_GLOBAL = /init:\s+restarted\s+([a-z0-9_]+)\s+\(pid\s+(\d+)\)/g;
const RE_CRASH_LOOP_GLOBAL =
  /init:\s+([a-z0-9_]+)\s+crash loop detected,\s*endpoint closed/g;
const RE_FAILED_RESTART_GLOBAL =
  /init:\s+failed to restart\s+([a-z0-9_]+),\s*endpoint closed/g;
const RE_SH_STARTED_GLOBAL = /init:\s+starting sh(?:\b|$)/g;
// `ps` columns: PID, PPID, class (svc|user), tier, state, name.
const RE_PS_ROW =
  /^\s*(\d+)\s+\d+\s+(?:svc|user)\s+\d+\s+(live|wait|exit|zombie)\s+([a-zA-Z0-9_]+)\s*$/;
const RE_MOUNT = /^mount:\s+(xv6|ext2|fat32)\s+on\s+(\S+)\s+dev\s+(\d+)\s*$/;
const RE_UMOUNT = /^umount:\s+(\S+)\s*$/;
const RE_FSCK_CLEAN =
  /^fsck:\s+(ext2|fat32)\s+dev\s+(\d+)\s+clean\s+\((\d+)\s+repaired\)\s*$/;
const RE_FSCK_FAILED = /^fsck:\s+failed\s*$/;
const RE_BENCH_WRITE =
  /^vfsbench:\s+write\s+(\d+)\s+x\s+(\d+)\s+bytes\s*=\s*(\d+)\s+ticks\s*$/;
const RE_BENCH_READ =
  /^vfsbench:\s+read\s+(\d+)\s+x\s+(\d+)\s+bytes\s*=\s*(\d+)\s+ticks\s*$/;
const RE_LS_ROW = /^(\S+)\s+([123])\s+(\d+)\s+(\d+)$/;

export function parseTelemetryLineEvents(rawLine: string): TelemetryEvent[] {
  const line = rawLine.replace(/\r/g, '').trimEnd();
  if (!line) return [];

  const events: TelemetryEvent[] = [];

  // Use matchAll() so /g regexes never leak lastIndex; sort by offset and preempt tools.
  // Scan init supervision events anywhere on the line so inline outputs like
  // "[2/9] testing fat32d... init: restarted fat32d (pid 12)" are never missed.
  const initMatches: Array<{ index: number; ev: TelemetryEvent }> = [];
  for (const m of line.matchAll(RE_RESTARTED_GLOBAL)) {
    if (isServiceId(m[1])) {
      initMatches.push({
        index: m.index ?? 0,
        ev: {
          kind: 'service_restarted',
          service: m[1],
          pid: Number(m[2]),
          raw: m[0],
        },
      });
    }
  }
  for (const m of line.matchAll(RE_CRASH_LOOP_GLOBAL)) {
    if (isServiceId(m[1])) {
      initMatches.push({
        index: m.index ?? 0,
        ev: {
          kind: 'service_fused',
          service: m[1],
          reason: 'crash_loop',
          raw: m[0],
        },
      });
    }
  }
  for (const m of line.matchAll(RE_FAILED_RESTART_GLOBAL)) {
    if (isServiceId(m[1])) {
      initMatches.push({
        index: m.index ?? 0,
        ev: {
          kind: 'service_fused',
          service: m[1],
          reason: 'failed',
          raw: m[0],
        },
      });
    }
  }
  for (const m of line.matchAll(RE_SH_STARTED_GLOBAL)) {
    initMatches.push({
      index: m.index ?? 0,
      ev: { kind: 'sh_started', raw: m[0] },
    });
  }

  if (initMatches.length > 0) {
    initMatches.sort((a, b) => a.index - b.index);
    for (const item of initMatches) events.push(item.ev);
    return events;
  }

  let m = RE_PS_ROW.exec(line);
  if (m) {
    events.push({
      kind: 'procdump_row',
      pid: Number(m[1]),
      procState: m[2],
      name: m[3],
    });
    return events;
  }

  m = RE_MOUNT.exec(line);
  if (m) {
    events.push({
      kind: 'mount',
      fstype: m[1] as VolumeId,
      mountPoint: m[2],
      dev: Number(m[3]),
      raw: line,
    });
    return events;
  }

  m = RE_UMOUNT.exec(line);
  if (m) {
    events.push({ kind: 'umount', mountPoint: m[1], raw: line });
    return events;
  }

  m = RE_FSCK_CLEAN.exec(line);
  if (m) {
    events.push({
      kind: 'fsck_clean',
      fstype: m[1] as 'ext2' | 'fat32',
      dev: Number(m[2]),
      repaired: Number(m[3]),
      raw: line,
    });
    return events;
  }

  if (RE_FSCK_FAILED.test(line)) {
    events.push({ kind: 'fsck_failed', raw: line });
    return events;
  }

  m = RE_BENCH_WRITE.exec(line);
  if (m) {
    events.push({
      kind: 'vfsbench_write',
      iters: Number(m[1]),
      bytes: Number(m[2]),
      ticks: Number(m[3]),
    });
    return events;
  }

  m = RE_BENCH_READ.exec(line);
  if (m) {
    events.push({
      kind: 'vfsbench_read',
      iters: Number(m[1]),
      bytes: Number(m[2]),
      ticks: Number(m[3]),
    });
    return events;
  }

  return events;
}

export function parseTelemetryLine(rawLine: string): TelemetryEvent | null {
  return parseTelemetryLineEvents(rawLine)[0] ?? null;
}

// Buffers trailing partial lines across arbitrary UART chunk boundaries.
export class TelemetryStreamParser {
  private remainder = '';

  feed(chunk: string): TelemetryEvent[] {
    const normalized = (this.remainder + chunk).replace(/\r\n/g, '\n').replace(/\r/g, '\n');
    const lines = normalized.split('\n');
    this.remainder = lines.pop() ?? '';

    const events: TelemetryEvent[] = [];
    for (const line of lines) {
      events.push(...parseTelemetryLineEvents(line));
    }
    return events;
  }

  reset(): void {
    this.remainder = '';
  }
}

// ---- Utility Output Parsers (ls, vfsbench, invariant suites) ----

export function parseLsOutput(rawBody: string, dirPath: string): FsEntry[] {
  const base = dirPath === '/' ? '' : dirPath.replace(/\/+$/, '');
  const entries: FsEntry[] = [];
  for (const rawLine of rawBody.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line || line.startsWith('init:') || line.startsWith('ls:')) continue;
    const m = RE_LS_ROW.exec(line);
    if (!m) continue;
    const name = m[1];
    if (name === '.' || name === '..') continue;
    const typeCode = Number(m[2]);
    const type: FsEntry['type'] =
      typeCode === 1 ? 'dir' : typeCode === 3 ? 'device' : 'file';
    entries.push({
      name,
      path: `${base}/${name}`,
      type,
      ino: Number(m[3]),
      size: Number(m[4]),
    });
  }
  entries.sort((a, b) => {
    if (a.type === 'dir' && b.type !== 'dir') return -1;
    if (a.type !== 'dir' && b.type === 'dir') return 1;
    return a.name.localeCompare(b.name);
  });
  return entries;
}

export interface ParsedVfsBench {
  iters: number;
  bytes: number;
  writeTicks: number;
  readTicks: number;
}

export function parseVfsBenchOutput(rawBody: string): ParsedVfsBench | null {
  let writeTicks: number | null = null;
  let readTicks: number | null = null;
  let iters = 0;
  let bytes = 0;

  for (const rawLine of rawBody.split(/\r?\n/)) {
    const line = rawLine.trim();
    const mw = RE_BENCH_WRITE.exec(line);
    if (mw) {
      iters = Number(mw[1]);
      bytes = Number(mw[2]);
      writeTicks = Number(mw[3]);
      continue;
    }
    const mr = RE_BENCH_READ.exec(line);
    if (mr) {
      readTicks = Number(mr[3]);
    }
  }

  if (writeTicks === null || readTicks === null) return null;
  return { iters, bytes, writeTicks, readTicks };
}

export function parseInvariantOutput(
  testId: InvariantTestId,
  rawBody: string
): { passed: boolean; summary: string } {
  switch (testId) {
    case 'ipctest': {
      const ok =
        rawBody.includes('=== ALL IPC TESTS PASSED! ===') &&
        !rawBody.includes('FAIL [ipctest.c');
      return {
        passed: ok,
        summary: ok
          ? '19/19 项能力授权、FROZEN 装配、动态 kpool、EIPC_TOPO、timerd 与 AsyncCall 回归全部通过'
          : 'ipctest 未出现全部通过标记，请检查右侧 QEMU 终端输出',
      };
    }
    case 'svcrecovertest': {
      const ok =
        rawBody.includes('svcrecovertest: ALL_OK') &&
        !rawBody.includes('svcrecovertest: FAIL');
      const restarts = (rawBody.match(/init:\s+restarted\s+/g) || []).length;
      return {
        passed: ok,
        summary: ok
          ? `ALL_OK · 实机完成 ${restarts} 次服务重启与洁净态幂等回归`
          : 'svcrecovertest 失败或超时，请查看右侧 QEMU 终端日志',
      };
    }
    case 'fscktest': {
      const ok =
        rawBody.includes('fscktest: ALL_OK') &&
        !rawBody.includes('fscktest: FAIL');
      const tok = /\[TOKEN:(FSCK_SELF_HEAL_OK_\d+)\]/.exec(rawBody);
      return {
        passed: ok,
        summary: ok
          ? `ALL_OK${tok ? ` · ${tok[1]}` : ''}`
          : 'fscktest 失败，请查看右侧 QEMU 终端输出',
      };
    }
    case 'dvmmap_pmem': {
      const dvOk = rawBody.includes('dvmmaptest: ALL_OK');
      const pmOk = rawBody.includes('pmemtest: ALL_OK');
      const ok =
        dvOk &&
        pmOk &&
        !rawBody.includes('dvmmaptest: FAIL') &&
        !rawBody.includes('pmemtest: FAIL');
      return {
        passed: ok,
        summary: ok
          ? 'dvmmaptest + pmemtest ALL_OK · 非特权 dev_map/dev_ctl 与固定 DMA 页均被内核拒绝'
          : `dvmmap=${dvOk ? 'OK' : 'FAIL'}, pmem=${pmOk ? 'OK' : 'FAIL'}`,
      };
    }
  }
}

// ---- Topology Relay Hop Builders & Command Inference ----

export interface InferredCommandPulse {
  edges: string[];
  kind: PulseKind;
  label?: string;
  command: string;
  hops: PulseHop[];
}

function makeFsRelayHops(
  vol: 'xv6' | 'ext2' | 'fat32'
): PulseHop[] {
  const fsNode = vol === 'xv6' ? 'xv6fsd' : vol === 'ext2' ? 'ext2d' : 'fat32d';
  const vfsToFs = vol === 'xv6' ? 'vfsd-xv6fsd' : vol === 'ext2' ? 'vfsd-ext2d' : 'vfsd-fat32d';
  const fsToBlk = vol === 'xv6' ? 'xv6fsd-virtio' : vol === 'ext2' ? 'ext2d-virtio' : 'fat32d-virtio';
  const badge =
    vol === 'xv6'
      ? '64b Slice: XV6 [0, FSSIZE)'
      : vol === 'ext2'
        ? '64b Slice: EXT2 [FSSIZE, +EXT2)'
        : '64b Slice: FAT32 [FAT32START..)';
  const fsNote = vol === 'xv6' ? '根卷 WAL + 128b bcache' : vol === 'ext2' ? '/mnt 独立地址空间' : '/fat LFN 独立缓存';

  return [
    {
      edge: 'sh-vfsd',
      direction: 'down',
      kind: 'sync',
      fromNode: 'sh',
      toNode: 'vfsd',
      protocol: 'vfs_abi · ipc_call_grant',
      isolation: 'CAP_VFSD · Tier 0→110',
    },
    {
      edge: vfsToFs,
      direction: 'down',
      kind: 'sync',
      fromNode: 'vfsd',
      toNode: fsNode,
      protocol: 'fs_abi · AsyncCall (ipc_acall)',
      isolation: `单调 Epoch Badge · ${fsNote}`,
    },
    {
      edge: fsToBlk,
      direction: 'down',
      kind: 'sync',
      fromNode: fsNode,
      toNode: 'virtio_diskd',
      protocol: 'blk_abi · BLK_OP_READ/WRITE',
      isolation: `内核盖戳 ${badge} · 零 FS 耦合`,
    },
    {
      edge: 'virtio-kernel',
      direction: 'down',
      kind: 'dma',
      fromNode: 'virtio_diskd',
      toNode: 'kernel',
      protocol: 'dev_map / dev_ctl / pmem · DMA',
      isolation: '独占 DEV_ID_BLK0 · HAL DMA 静默门禁',
    },
    {
      edge: 'virtio-kernel',
      direction: 'up',
      reversePath: true,
      kind: 'notify',
      fromNode: 'kernel',
      toNode: 'virtio_diskd',
      protocol: 'IRQ → CAP_N 异步完成通知',
      isolation: 'proc_priv.irq_mask 默认拒绝路由',
    },
    {
      edge: fsToBlk,
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'virtio_diskd',
      toNode: fsNode,
      protocol: 'ipc_reply · 零拷贝回写',
      isolation: '调用期 Grant 回复即自动撤销',
    },
    {
      edge: vfsToFs,
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: fsNode,
      toNode: 'vfsd',
      protocol: 'IPC_MSG_ASYNC · 按需 ipc_areap 收割',
      isolation: '非阻塞收割 · 4K 页池事件循环',
    },
    {
      edge: 'sh-vfsd',
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'vfsd',
      toNode: 'sh',
      protocol: 'ipc_reply · POSIX 系统调用返回',
      isolation: '用户态应用零硬件接触',
    },
  ];
}

function makeConsoleRelayHops(): PulseHop[] {
  return [
    {
      edge: 'sh-vfsd',
      direction: 'down',
      kind: 'sync',
      fromNode: 'sh',
      toNode: 'vfsd',
      protocol: 'vfs_abi · VFS_OP_WRITE',
      isolation: 'CAP_VFSD · Tier 0→110',
    },
    {
      edge: 'vfsd-consoled',
      direction: 'down',
      kind: 'sync',
      fromNode: 'vfsd',
      toNode: 'consoled',
      protocol: 'console_abi · 1-TX AsyncCall',
      isolation: '零硬件特权 · 零反向能力 (T110→120)',
    },
    {
      edge: 'consoled-uartd',
      direction: 'down',
      kind: 'sync',
      fromNode: 'consoled',
      toNode: 'uartd',
      protocol: 'uart_abi · UART_OP_WRITE',
      isolation: '4K TX 环形缓冲 · Tier 120→130',
    },
    {
      edge: 'uartd-kernel',
      direction: 'down',
      kind: 'dma',
      fromNode: 'uartd',
      toNode: 'kernel',
      protocol: 'dev_map(UART0, 0) · 16550A MMIO',
      isolation: '独占 DEV_ID_UART0 · proc_priv 门控',
    },
    {
      edge: 'uartd-kernel',
      direction: 'up',
      reversePath: true,
      kind: 'notify',
      fromNode: 'kernel',
      toNode: 'uartd',
      protocol: 'UART0_IRQ → CAP_N 异步中断',
      isolation: 'proc_priv.irq_mask 默认拒绝路由',
    },
    {
      edge: 'uartd-consoled',
      direction: 'up',
      reversePath: false,
      kind: 'notify',
      fromNode: 'uartd',
      toNode: 'consoled',
      protocol: 'CAP_N · UART_TX/RX 异步上报',
      isolation: '非阻塞通知（免 EIPC_TOPO 死锁）',
    },
    {
      edge: 'vfsd-consoled',
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'consoled',
      toNode: 'vfsd',
      protocol: 'IPC_MSG_ASYNC · AsyncCall 完成直收',
      isolation: 'consoled 零反向能力 · 严格自顶向下 DAG',
    },
    {
      edge: 'sh-vfsd',
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'vfsd',
      toNode: 'sh',
      protocol: 'ipc_reply · 终端输出返回',
      isolation: '用户态隔离闭环完成',
    },
  ];
}

function makePsRelayHops(svcOnly: boolean): PulseHop[] {
  const hops: PulseHop[] = [
    {
      edge: 'sh-init',
      direction: 'down',
      kind: 'sync',
      fromNode: 'sh',
      toNode: 'init',
      protocol: 'srv_abi · SRV_OP_LIST',
      isolation: 'CAP_SRVD · SRV_BADGE_QUERY 只读目录',
    },
    {
      edge: 'sh-init',
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'init',
      toNode: 'sh',
      protocol: 'ipc_reply · 10 核心服务权威列表',
      isolation: '用户进程不可伪造服务目录',
    },
  ];
  if (!svcOnly) {
    hops.push(
      {
        edge: 'sh-procd',
        direction: 'down',
        kind: 'sync',
        fromNode: 'sh',
        toNode: 'procd',
        protocol: 'pm_abi · PM_OP_PROCLIST',
        isolation: 'CAP_PROCD · Tier 0→105 用户进程表',
      },
      {
        edge: 'sh-procd',
        direction: 'up',
        reversePath: true,
        kind: 'sync',
        fromNode: 'procd',
        toNode: 'sh',
        protocol: 'ipc_reply · 合并 PID 升序输出',
        isolation: 'procd 仅托管 POSIX 用户进程树',
      }
    );
  }
  return hops;
}

function makeProcRelayHops(): PulseHop[] {
  return [
    {
      edge: 'sh-procd',
      direction: 'down',
      kind: 'sync',
      fromNode: 'sh',
      toNode: 'procd',
      protocol: 'pm_abi · PM_OP_FORK / EXEC',
      isolation: 'CAP_PROCD · Tier 0→105 用户态 TCB',
    },
    {
      edge: 'procd-vfsd',
      direction: 'down',
      kind: 'sync',
      fromNode: 'procd',
      toNode: 'vfsd',
      protocol: 'vfs_abi · AsyncCall ELF/FD 协同',
      isolation: '内核盖戳 VFS_BADGE_PM · Tier 105→110',
    },
    {
      edge: 'procd-vfsd',
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'vfsd',
      toNode: 'procd',
      protocol: 'IPC_MSG_ASYNC · 非阻塞完成直收',
      isolation: 'vfsd 零 procd 反向能力',
    },
    {
      edge: 'sh-procd',
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'procd',
      toNode: 'sh',
      protocol: 'ipc_reply · FROZEN 装配 / ELF 提交完成',
      isolation: '用户态进程树管理闭环',
    },
  ];
}

function makeTimerRelayHops(): PulseHop[] {
  return [
    {
      edge: 'sh-timerd',
      direction: 'down',
      kind: 'sync',
      fromNode: 'sh',
      toNode: 'timerd',
      protocol: 'timer_abi · TIMER_OP_SLEEP',
      isolation: 'CAP_TIMERD · Tier 0→135 叶子服务',
    },
    {
      edge: 'timerd-kernel',
      direction: 'down',
      kind: 'dma',
      fromNode: 'timerd',
      toNode: 'kernel',
      protocol: 'SYS_timer_ctl · 单截止期设定',
      isolation: '独占 SYSCALL_MASK_TIMER 权限',
    },
    {
      edge: 'timerd-kernel',
      direction: 'up',
      reversePath: true,
      kind: 'notify',
      fromNode: 'kernel',
      toNode: 'timerd',
      protocol: 'TIMER_NOTIFY_TICK · 到期唤醒',
      isolation: '零内核全表扫描 · O(log N) 最小堆',
    },
    {
      edge: 'sh-timerd',
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'timerd',
      toNode: 'sh',
      protocol: 'ipc_reply · 定时延时完成返回',
      isolation: '0-tick 瞬时自愈叶子节点',
    },
  ];
}

// Multi-volume commands emit separate pulses merged later by QemuSession.
export function inferCommandPulses(command: string): InferredCommandPulse[] {
  const pulses: InferredCommandPulse[] = [];
  const lower = command.trim();
  if (!lower) return pulses;

  const touchesPs = lower === 'ps' || lower.startsWith('ps ');
  const psSvcOnly = /^ps\s+-s(?:\s|$)/.test(lower);
  const touchesProc =
    !touchesPs &&
    (lower.startsWith('forktest') ||
      lower.startsWith('cowtest') ||
      lower.startsWith('envtest'));
  const touchesTimer = lower.startsWith('sleep ') || lower.includes('timerd');
  const touchesExt2 =
    lower.includes('/mnt') || lower.includes('ext2') || lower.includes('fscktest');
  const touchesFat =
    lower.includes('/fat') || lower.includes('fat32') || lower.includes('fscktest');
  const touchesRoot =
    !touchesExt2 &&
    !touchesFat &&
    !touchesPs &&
    !touchesProc &&
    !touchesTimer &&
    (lower.startsWith('ls') ||
      lower.startsWith('cat') ||
      lower.startsWith('mkdir') ||
      lower.startsWith('rm') ||
      lower.startsWith('ipcdemo') ||
      lower.startsWith('ipctest') ||
      lower.includes('vfsbench /'));

  if (touchesPs) {
    pulses.push({
      edges: psSvcOnly ? ['sh-init'] : ['sh-init', 'sh-procd'],
      kind: 'sync',
      label: psSvcOnly ? 'srv_abi (ps -s)' : 'srv_abi + pm_abi (ps)',
      command: lower,
      hops: makePsRelayHops(psSvcOnly),
    });
  }
  if (touchesProc) {
    pulses.push({
      edges: ['sh-procd', 'procd-vfsd'],
      kind: 'sync',
      label: 'pm_abi / fork-exec',
      command: lower,
      hops: makeProcRelayHops(),
    });
  }
  if (touchesTimer) {
    pulses.push({
      edges: ['sh-timerd', 'timerd-kernel'],
      kind: 'sync',
      label: 'timer_abi',
      command: lower,
      hops: makeTimerRelayHops(),
    });
  }
  if (touchesExt2) {
    pulses.push({
      edges: ['sh-vfsd', 'vfsd-ext2d', 'ext2d-virtio', 'virtio-kernel'],
      kind: 'sync',
      label: 'ext2 I/O',
      command: lower,
      hops: makeFsRelayHops('ext2'),
    });
  }
  if (touchesFat) {
    pulses.push({
      edges: ['sh-vfsd', 'vfsd-fat32d', 'fat32d-virtio', 'virtio-kernel'],
      kind: 'sync',
      label: 'FAT32 I/O',
      command: lower,
      hops: makeFsRelayHops('fat32'),
    });
  }
  if (touchesRoot) {
    pulses.push({
      edges: ['sh-vfsd', 'vfsd-xv6fsd', 'xv6fsd-virtio', 'virtio-kernel'],
      kind: 'sync',
      label: 'xv6fs I/O',
      command: lower,
      hops: makeFsRelayHops('xv6'),
    });
  }
  if (pulses.length === 0) {
    pulses.push({
      edges: ['sh-vfsd', 'vfsd-consoled', 'consoled-uartd'],
      kind: 'sync',
      label: 'vfs_abi',
      command: lower,
      hops: makeConsoleRelayHops(),
    });
  }
  return pulses;
}

// ---- Structured ipcdemo Parser & Streaming Phase Timings ----

const IPC_LAB_CASE_SET = new Set<string>(['badge', 'topo', 'grant', 'async', 'bench']);

export function isIpcLabCaseId(v: string): v is IpcLabCaseId {
  return IPC_LAB_CASE_SET.has(v);
}

function parseKvFields(rest: string): Record<string, string> {
  const out: Record<string, string> = {};
  for (const tok of rest.trim().split(/\s+/)) {
    const eq = tok.indexOf('=');
    if (eq > 0) {
      out[tok.slice(0, eq)] = tok.slice(eq + 1);
    }
  }
  return out;
}

export interface IpcDemoLineTimings {
  caseStartMs: Map<IpcLabCaseId, number>;
  caseEndMs: Map<IpcLabCaseId, number>;
  phaseMs: Map<string, number>;
}

export function createIpcDemoLineTimings(): IpcDemoLineTimings {
  return {
    caseStartMs: new Map(),
    caseEndMs: new Map(),
    phaseMs: new Map(),
  };
}

export function recordIpcDemoTimingLine(
  timings: IpcDemoLineTimings,
  rawLine: string,
  nowMs: number
): void {
  const line = rawLine.trim();
  if (!line.startsWith('[ipcdemo] ')) return;
  const body = line.slice('[ipcdemo] '.length);
  const sp = body.indexOf(' ');
  if (sp < 0) return;
  const tag = body.slice(0, sp);
  const kv = parseKvFields(body.slice(sp + 1));
  const cid = kv.case;
  if (!cid || !isIpcLabCaseId(cid)) return;

  if (tag === 'BEGIN') {
    timings.caseStartMs.set(cid, nowMs);
  } else if (tag === 'END') {
    timings.caseEndMs.set(cid, nowMs);
  } else if (tag === 'PHASE' && kv.name) {
    timings.phaseMs.set(`${cid}:${kv.name}`, nowMs);
  }
}

export function parseIpcDemoOutput(
  rawBody: string,
  arch: Arch,
  timings?: IpcDemoLineTimings,
  totalWallMs?: number
): IpcLabCaseResult[] {
  const builders = new Map<
    IpcLabCaseId,
    {
      actors: IpcLabActor[];
      checks: IpcLabCheck[];
      metrics: IpcLabMetric[];
      rawLines: string[];
      ended: boolean;
      ok: boolean;
      ticks: number;
    }
  >();
  const order: IpcLabCaseId[] = [];

  const ensure = (id: IpcLabCaseId) => {
    let b = builders.get(id);
    if (!b) {
      b = {
        actors: [],
        checks: [],
        metrics: [],
        rawLines: [],
        ended: false,
        ok: false,
        ticks: 0,
      };
      builders.set(id, b);
      order.push(id);
    }
    return b;
  };

  for (const rawLine of rawBody.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line.startsWith('[ipcdemo] ')) continue;
    const body = line.slice('[ipcdemo] '.length);
    const sp = body.indexOf(' ');
    if (sp < 0) continue;
    const tag = body.slice(0, sp);
    const kv = parseKvFields(body.slice(sp + 1));
    const cid = kv.case;
    if (!cid || !isIpcLabCaseId(cid)) continue;

    const b = ensure(cid);
    b.rawLines.push(line);

    if (tag === 'ACTOR') {
      const pid = Number(kv.pid);
      const tier = kv.tier !== undefined ? Number(kv.tier) : undefined;
      if (kv.role && Number.isFinite(pid)) {
        b.actors.push({
          role: kv.role,
          pid,
          ...(tier !== undefined && Number.isFinite(tier) ? { tier } : {}),
        });
      }
    } else if (tag === 'CHECK') {
      b.checks.push({
        id: kv.id ?? 'check',
        op: kv.op ?? '',
        rc: Number(kv.rc ?? 0),
        expect: Number(kv.expect ?? 0),
        ok: kv.ok === '1',
        detail: kv.detail ?? '',
      });
    } else if (tag === 'PHASE') {
      const pname = kv.name ?? '';
      // Missing host arrival stamps default wallMs to 0 while keeping guest ticks.
      if (cid === 'async' && pname === 'sync_end') {
        const t0 = timings?.phaseMs.get('async:sync_start');
        const t1 = timings?.phaseMs.get('async:sync_end');
        const wallMs =
          t0 !== undefined && t1 !== undefined ? Math.max(1, Math.round(t1 - t0)) : 0;
        b.metrics.push({
          key: 'sync_serial',
          label: '同步串行 ipc_call',
          ticks: Number(kv.ticks ?? 0),
          wallMs,
          count: Number(kv.count ?? 6),
        });
      } else if (cid === 'async' && pname === 'async_end') {
        const t0 = timings?.phaseMs.get('async:async_start');
        const t1 = timings?.phaseMs.get('async:async_end');
        const wallMs =
          t0 !== undefined && t1 !== undefined ? Math.max(1, Math.round(t1 - t0)) : 0;
        b.metrics.push({
          key: 'async_pipeline',
          label: '并发管线 ipc_acall/areap',
          ticks: Number(kv.ticks ?? 0),
          wallMs,
          count: Number(kv.count ?? 6),
          extra: {
            ...(kv.peak ? { peak: kv.peak } : {}),
            ...(kv.order ? { order: kv.order } : {}),
          },
        });
      } else if (cid === 'bench' && pname === 'ipc_end') {
        const t0 = timings?.phaseMs.get('bench:ipc_start');
        const t1 = timings?.phaseMs.get('bench:ipc_end');
        const wallMs =
          t0 !== undefined && t1 !== undefined ? Math.max(1, Math.round(t1 - t0)) : 0;
        b.metrics.push({
          key: 'ipc_direct',
          label: '内核直连 ipc_call + reply_recv',
          ticks: Number(kv.ticks ?? 0),
          wallMs,
          count: Number(kv.count ?? 2000),
          extra: {
            ...(kv.req ? { req: kv.req } : {}),
            ...(kv.resp ? { resp: kv.resp } : {}),
          },
        });
      } else if (cid === 'bench' && pname === 'pipe_end') {
        const t0 = timings?.phaseMs.get('bench:pipe_start');
        const t1 = timings?.phaseMs.get('bench:pipe_end');
        const wallMs =
          t0 !== undefined && t1 !== undefined ? Math.max(1, Math.round(t1 - t0)) : 0;
        b.metrics.push({
          key: 'vfs_pipe',
          label: '用户态 POSIX pipe (经 vfsd)',
          ticks: Number(kv.ticks ?? 0),
          wallMs,
          count: Number(kv.count ?? 2000),
          extra: {
            ...(kv.req ? { req: kv.req } : {}),
            ...(kv.resp ? { resp: kv.resp } : {}),
          },
        });
      }
    } else if (tag === 'END') {
      b.ended = true;
      b.ok = kv.ok === '1';
      b.ticks = Number(kv.ticks ?? 0);
    }
  }

  const now = Date.now();
  return order.map((id) => {
    const b = builders.get(id)!;
    const t0 = timings?.caseStartMs.get(id);
    const t1 = timings?.caseEndMs.get(id);
    let wallMs =
      t0 !== undefined && t1 !== undefined ? Math.max(1, Math.round(t1 - t0)) : 0;
    if (wallMs === 0 && order.length === 1 && totalWallMs !== undefined) {
      wallMs = Math.max(1, Math.round(totalWallMs));
    }
    const passed = b.ended && b.ok && b.checks.length > 0 && b.checks.every((c) => c.ok);
    return {
      id,
      arch,
      passed,
      ticks: b.ticks,
      wallMs,
      actors: b.actors,
      checks: b.checks,
      metrics: b.metrics,
      raw: b.rawLines.join('\n'),
      at: now,
    };
  });
}
