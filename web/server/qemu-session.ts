// SPDX-License-Identifier: BSD-2-Clause
// Live dual-architecture QEMU session manager with isolated temp fs.img copy,
// PGID-safe teardown, single-flight UART-paced command queue, and zero-polling
// event-driven PID/service tracking.

import { EventEmitter } from 'node:events';
import { execFileSync, spawn, type ChildProcess } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { performance } from 'node:perf_hooks';
import { StringDecoder } from 'node:string_decoder';
import {
  DEFAULT_CPU_COUNT,
  MAX_CPU_COUNT,
  MIN_CPU_COUNT,
  type Arch,
  type AvalancheResult,
  type AvalancheServiceDelta,
  type CrashLoopResult,
  type FsckResult,
  type KillResult,
  type PulseEvent,
  type PulseHop,
  type PulseKind,
  type ServiceId,
  type ServiceState,
  type SessionSnapshot,
  type VolumeId,
  type VolumeState,
} from '../shared/protocol.js';
import {
  inferCommandPulses,
  isServiceId,
  TelemetryStreamParser,
  type TelemetryEvent,
} from './telemetry-parser.js';

const ALL_SERVICES: ServiceId[] = [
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
];

// Protected user-space TCB processes rejected by kernel kkill().
const PROTECTED_SERVICES = new Set<ServiceId>(['init', 'procd']);

const DAEMON_SERVICES: Array<Exclude<ServiceId, 'init' | 'procd'>> = [
  'timerd',
  'uartd',
  'consoled',
  'virtio_diskd',
  'xv6fsd',
  'ext2d',
  'fat32d',
  'vfsd',
];

// Throttle UART stdin writes to avoid overflowing QEMU's 16550A RX FIFO (16 bytes).
const UART_CHUNK_BYTES = 24;
const UART_CHUNK_DELAY_MS = 12;

function sleep(ms: number): Promise<void> {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

function makeInitialServices(): Record<ServiceId, ServiceState> {
  const out = {} as Record<ServiceId, ServiceState>;
  for (const id of ALL_SERVICES) {
    out[id] = {
      id,
      pid: null,
      prevPid: null,
      procState: 'boot',
      status: 'booting',
      restartCount: 0,
      lastRecoveryMs: null,
      lastEventAt: null,
      verified: false,
    };
  }
  return out;
}

function makeInitialVolumes(): Record<VolumeId, VolumeState> {
  return {
    xv6: {
      id: 'xv6',
      label: 'xv6fs',
      fstype: 'xv6',
      mountPoint: '/',
      dev: 1,
      service: 'xv6fsd',
      mounted: true,
      lastFsck: null,
    },
    ext2: {
      id: 'ext2',
      label: 'ext2',
      fstype: 'ext2',
      mountPoint: '/mnt',
      dev: 2,
      service: 'ext2d',
      mounted: false,
      lastFsck: null,
    },
    fat32: {
      id: 'fat32',
      label: 'FAT32',
      fstype: 'fat32',
      mountPoint: '/fat',
      dev: 3,
      service: 'fat32d',
      mounted: false,
      lastFsck: null,
    },
  };
}

// Clone fs.img to an isolated temp file, preferring CoW reflinks.
function copyDiskImageIsolated(srcPath: string, dstPath: string): void {
  try {
    execFileSync('cp', ['--reflink=auto', srcPath, dstPath], {
      stdio: 'ignore',
    });
  } catch {
    fs.copyFileSync(srcPath, dstPath);
  }
}

// Strip echoed command line and trailing xv6 "$ " prompt from captured UART output.
export function extractCommandBody(
  rawSegment: string,
  sentCommand: string,
  opts?: { preserveTrailingNewline?: boolean }
): string {
  let text = rawSegment.replace(/\r\n/g, '\n').replace(/\r/g, '\n');
  const trimmedCmd = sentCommand.trim();
  const firstNl = text.indexOf('\n');
  if (firstNl !== -1) {
    const firstLine = text.slice(0, firstNl).replace(/^\$\s*/, '').trim();
    if (firstLine === trimmedCmd || firstLine.endsWith(trimmedCmd)) {
      text = text.slice(firstNl + 1);
    }
  }
  if (opts?.preserveTrailingNewline) {
    // xv6 sh.c writes exact 2-byte prompt "$ "; strip only the prompt so
    // files ending with '\n', '$', or '$ ' round-trip byte-for-byte.
    text = text.replace(/\$ $/, '');
  } else {
    // Strip trailing xv6 shell prompt `$ ` (possibly prefixed by a newline)
    text = text.replace(/\n?\$ $/, '').replace(/\n?\$\s*$/, '');
  }
  return text;
}

export interface ExecCommandResult {
  raw: string;
  body: string;
  wallMs: number;
}

interface PendingWaiter {
  predicate: (ev: TelemetryEvent) => boolean;
  resolve: (ev: TelemetryEvent) => void;
  reject: (err: Error) => void;
  timer: NodeJS.Timeout;
}

// ---- QemuSession State Machine ----

export class QemuSession extends EventEmitter {
  private readonly repoRoot: string;
  private arch: Arch = 'riscv';
  private cpus: number = DEFAULT_CPU_COUNT;
  private sessionId = '';
  private proc: ChildProcess | null = null;
  private tmpFsImg: string | null = null;
  private parser = new TelemetryStreamParser();
  private decoder = new StringDecoder('utf8');
  private rawLog = '';
  private terminalHistory = '';
  private readonly maxTerminalHistory = 64 * 1024;
  private services = makeInitialServices();
  private volumes = makeInitialVolumes();
  private shPid: number | null = null;
  private shPrevPid: number | null = null;
  private shRecoveryMs: number | null = null;
  private shRestartCount = 0;
  private shVerified = false;
  private ready = false;
  private bootMs: number | null = null;
  private bootedAt = Date.now();
  private suppressTerminal = false;
  private hasDirtyUserStdin = false;
  private userLineBuf = '';
  private streamLineRem = '';
  private activeLineListener: ((line: string, nowMs: number) => void) | null = null;
  private busy = false;
  private busyLabel: string | null = null;
  private queue: Promise<void> = Promise.resolve();
  private lifecycleChain: Promise<void> = Promise.resolve();
  private pulseSeq = 0;
  private eventWaiters: PendingWaiter[] = [];
  private outputWaiters: Array<() => void> = [];
  private pendingKillStart = new Map<ServiceId, number>();
  private probeCollector: {
    services: Map<ServiceId, { pid: number; procState: string }>;
    shPid: number | null;
  } | null = null;
  private generation = 0;

  constructor(repoRoot: string) {
    super();
    this.repoRoot = path.resolve(repoRoot);
  }

  getSnapshot(): SessionSnapshot {
    return {
      sessionId: this.sessionId,
      arch: this.arch,
      cpus: this.cpus,
      ready: this.ready,
      busy: this.busy,
      busyLabel: this.busyLabel,
      bootMs: this.bootMs,
      shPid: this.shPid,
      shPrevPid: this.shPrevPid,
      shRecoveryMs: this.shRecoveryMs,
      shRestartCount: this.shRestartCount,
      shVerified: this.shVerified,
      services: structuredClone(this.services),
      volumes: structuredClone(this.volumes),
      bootedAt: this.bootedAt,
    };
  }

  getTerminalHistory(): string {
    return this.terminalHistory;
  }

  getArch(): Arch {
    return this.arch;
  }

  getCpus(): number {
    return this.cpus;
  }

  recordFsckResult(volume: 'ext2' | 'fat32', result: FsckResult): void {
    this.volumes[volume].lastFsck = result;
    this.emitSnapshot();
  }

  /**
   * Wait until init's SVC_RAPID_WINDOW_TICKS (50 ticks ≈ 5s) rapid-restart window
   * has expired for the specified services so tests like svcrecovertest (which
   * intentionally consume 5/5 ext2d restarts before their internal pause(55)) do
   * not inherit prior crash streaks and trip the crash-loop circuit breaker.
   */
  async waitCrashWindowCooldown(
    services: ServiceId[] = [
      'ext2d',
      'fat32d',
      'xv6fsd',
      'virtio_diskd',
      'consoled',
      'uartd',
      'timerd',
    ],
    windowMs = 5600
  ): Promise<number> {
    let latest = 0;
    for (const id of services) {
      const ts = this.services[id].lastEventAt;
      if (ts && ts > latest) latest = ts;
    }
    if (latest === 0) return 0;
    const remaining = windowMs - (Date.now() - latest);
    if (remaining <= 0) return 0;
    return this.enqueue(`等待 init 5s 崩溃窗冷却 (${Math.ceil(remaining / 1000)}s)...`, async () => {
      const stillLeft = windowMs - (Date.now() - latest);
      if (stillLeft > 0) {
        await sleep(stillLeft);
      }
      return Math.max(0, stillLeft);
    });
  }

  private emitSnapshot(): void {
    this.emit('snapshot', this.getSnapshot());
  }

  emitPulse(
    edges: string[],
    kind: PulseKind,
    label?: string,
    extra?: { command?: string; hops?: PulseHop[] }
  ): void {
    const pulse: PulseEvent = {
      id: `p-${++this.pulseSeq}`,
      edges,
      kind,
      label,
      ...(extra?.command ? { command: extra.command } : {}),
      ...(extra?.hops && extra.hops.length > 0 ? { hops: extra.hops } : {}),
      ts: Date.now(),
    };
    this.emit('pulse', pulse);
  }

  private emitCommandRelay(command: string): void {
    const pulses = inferCommandPulses(command);
    if (pulses.length === 0) return;
    if (pulses.length === 1) {
      const p = pulses[0];
      this.emitPulse(p.edges, p.kind, p.label, {
        command: p.command,
        hops: p.hops,
      });
      return;
    }
    // Merge multi-volume commands (e.g. `cat /mnt/a > /fat/b`) into one unbroken
    // sequential relay chain so the second volume does not preempt the first.
    const mergedEdges = Array.from(new Set(pulses.flatMap((p) => p.edges)));
    const mergedHops = pulses.flatMap((p) => p.hops);
    const mergedLabel = pulses.map((p) => p.label).filter(Boolean).join(' → ');
    this.emitPulse(mergedEdges, pulses[0].kind, mergedLabel, {
      command: pulses[0].command,
      hops: mergedHops,
    });
  }

  private emitRecoveryStep(
    service: ServiceId,
    stepIndex: number,
    totalSteps: number,
    label: string
  ): void {
    this.emit('recovery_step', { service, stepIndex, totalSteps, label });
  }

  private appendTerminal(chunk: string): void {
    if (this.suppressTerminal) return;
    this.terminalHistory += chunk;
    if (this.terminalHistory.length > this.maxTerminalHistory) {
      this.terminalHistory = this.terminalHistory.slice(-this.maxTerminalHistory);
    }
    this.emit('terminal', chunk);
  }

  private notifyOutputWaiters(): void {
    const waiters = this.outputWaiters;
    this.outputWaiters = [];
    for (const fn of waiters) fn();
  }

  private waitForOutputTick(maxMs: number): Promise<void> {
    return new Promise((resolve) => {
      let settled = false;
      const done = () => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        resolve();
      };
      const timer = setTimeout(() => {
        const idx = this.outputWaiters.indexOf(done);
        if (idx >= 0) this.outputWaiters.splice(idx, 1);
        done();
      }, maxMs);
      this.outputWaiters.push(done);
    });
  }

  private waitForEvent(
    predicate: (ev: TelemetryEvent) => boolean,
    timeoutMs: number,
    timeoutMsg: string
  ): Promise<TelemetryEvent> {
    return new Promise((resolve, reject) => {
      const waiter: PendingWaiter = {
        predicate,
        resolve: (ev) => {
          clearTimeout(waiter.timer);
          resolve(ev);
        },
        reject: (err) => {
          clearTimeout(waiter.timer);
          reject(err);
        },
        timer: setTimeout(() => {
          const idx = this.eventWaiters.indexOf(waiter);
          if (idx >= 0) this.eventWaiters.splice(idx, 1);
          reject(new Error(timeoutMsg));
        }, timeoutMs),
      };
      this.eventWaiters.push(waiter);
    });
  }

  private rejectAllWaiters(reason: string): void {
    const waiters = this.eventWaiters.splice(0);
    for (const w of waiters) {
      w.reject(new Error(reason));
    }
    this.notifyOutputWaiters();
  }

  private handleTelemetryEvent(ev: TelemetryEvent): void {
    let snapshotDirty = false;

    switch (ev.kind) {
      case 'procdump_row': {
        // Skip zombie rows so exiting instances never overwrite a newly respawned PID.
        if (ev.procState === 'zombie') {
          break;
        }
        if (this.probeCollector) {
          if (ev.name === 'sh') {
            this.probeCollector.shPid = ev.pid;
          } else if (isServiceId(ev.name)) {
            this.probeCollector.services.set(ev.name, {
              pid: ev.pid,
              procState: ev.procState,
            });
          }
        }
        if (ev.name === 'sh') {
          this.shPid = ev.pid;
          snapshotDirty = true;
        } else if (isServiceId(ev.name)) {
          const svc = this.services[ev.name];
          svc.pid = ev.pid;
          svc.procState = ev.procState;
          if (svc.status === 'booting' || svc.status === 'recovering') {
            svc.status = 'healthy';
          }
          snapshotDirty = true;
        }
        break;
      }

      case 'service_restarted': {
        const svc = this.services[ev.service];
        const oldPid = svc.pid;
        const t0 = this.pendingKillStart.get(ev.service);
        const recoveryMs =
          t0 !== undefined ? Math.max(1, Math.round(performance.now() - t0)) : null;
        this.pendingKillStart.delete(ev.service);

        svc.prevPid = oldPid;
        svc.pid = ev.pid;
        svc.procState = 'live';
        svc.status = 'healthy';
        svc.restartCount += 1;
        svc.lastRecoveryMs = recoveryMs;
        svc.lastEventAt = Date.now();
        svc.verified = true;

        // Restarting vfsd invalidates all secondary mounts in the guest mount table.
        if (ev.service === 'vfsd') {
          this.volumes.ext2.mounted = false;
          this.volumes.fat32.mounted = false;
        }

        this.emitPulse([`init-${ev.service}`], 'init', `init → ${ev.service} #${ev.pid}`);
        this.emit('service_event', {
          event: 'restarted',
          service: ev.service,
          oldPid,
          newPid: ev.pid,
          recoveryMs,
          raw: ev.raw,
        });
        snapshotDirty = true;
        break;
      }

      case 'service_fused': {
        const svc = this.services[ev.service];
        const oldPid = svc.pid;
        this.pendingKillStart.delete(ev.service);
        svc.prevPid = oldPid;
        svc.pid = null;
        svc.procState = 'closed';
        svc.status = 'fused';
        svc.lastEventAt = Date.now();
        svc.verified = true;

        if (ev.service === 'ext2d') this.volumes.ext2.mounted = false;
        if (ev.service === 'fat32d') this.volumes.fat32.mounted = false;

        this.emitPulse([`init-${ev.service}`], 'dead', 'crash loop 熔断');
        this.emit('service_event', {
          event: 'fused',
          service: ev.service,
          oldPid,
          newPid: null,
          recoveryMs: null,
          raw: ev.raw,
        });
        snapshotDirty = true;
        break;
      }

      case 'sh_started': {
        if (this.ready) {
          this.shRestartCount += 1;
        }
        this.emit('service_event', {
          event: 'sh_started',
          service: 'sh',
          oldPid: null,
          newPid: null,
          recoveryMs: null,
          raw: ev.raw,
        });
        snapshotDirty = true;
        break;
      }

      case 'mount': {
        if (ev.mountPoint === '/mnt') {
          this.volumes.ext2.mounted = true;
          snapshotDirty = true;
        } else if (ev.mountPoint === '/fat') {
          this.volumes.fat32.mounted = true;
          snapshotDirty = true;
        }
        break;
      }

      case 'umount': {
        if (ev.mountPoint === '/mnt') {
          this.volumes.ext2.mounted = false;
          snapshotDirty = true;
        } else if (ev.mountPoint === '/fat') {
          this.volumes.fat32.mounted = false;
          snapshotDirty = true;
        }
        break;
      }

      case 'fsck_clean': {
        const vol = this.volumes[ev.fstype];
        vol.lastFsck = {
          volume: ev.fstype,
          ok: true,
          repaired: ev.repaired,
          mountedRejected: false,
          raw: ev.raw,
          at: Date.now(),
        };
        snapshotDirty = true;
        break;
      }

      default:
        break;
    }

    // Reverse iteration keeps splicing matched waiters safe.
    // Dispatch waiters in order
    for (let i = this.eventWaiters.length - 1; i >= 0; i--) {
      const w = this.eventWaiters[i];
      if (w.predicate(ev)) {
        this.eventWaiters.splice(i, 1);
        w.resolve(ev);
      }
    }

    if (snapshotDirty) {
      this.emitSnapshot();
    }
  }

  private checkPrebuiltExists(arch: Arch): { kernel: string; fsImg: string } {
    const kernel = path.join(this.repoRoot, 'build', arch, 'kernel', 'kernel');
    const fsImg = path.join(this.repoRoot, 'build', arch, 'fs.img');
    if (!fs.existsSync(kernel)) {
      throw new Error(
        `Missing prebuilt ${arch} kernel: ${kernel}. Run: make -C src ARCH=${arch} kernel/kernel fs.img`
      );
    }
    if (!fs.existsSync(fsImg)) {
      throw new Error(
        `Missing prebuilt ${arch} fs.img: ${fsImg}. Run: make -C src ARCH=${arch} kernel/kernel fs.img`
      );
    }
    return { kernel, fsImg };
  }

  // Serialize start()/stop() transitions via a promise chain so cold boots never overlap.
  private runLifecycle<T>(task: () => Promise<T>): Promise<T> {
    const next = this.lifecycleChain.then(task, task);
    this.lifecycleChain = next.then(
      () => undefined,
      () => undefined
    );
    return next;
  }

  async start(
    arch: Arch = 'riscv',
    reason = 'boot',
    cpus?: number
  ): Promise<SessionSnapshot> {
    return this.runLifecycle(() => this.startLocked(arch, reason, cpus));
  }

  private async startLocked(
    arch: Arch = 'riscv',
    reason = 'boot',
    cpus?: number
  ): Promise<SessionSnapshot> {
    await this.stopLocked();
    const myGen = ++this.generation;
    this.arch = arch;
    if (cpus !== undefined) {
      if (!Number.isInteger(cpus) || cpus < MIN_CPU_COUNT || cpus > MAX_CPU_COUNT) {
        throw new Error(`Invalid CPU count: ${cpus} (expected integer ${MIN_CPU_COUNT}..${MAX_CPU_COUNT})`);
      }
      this.cpus = cpus;
    }
    this.sessionId = `${arch}-${this.cpus}c-${Date.now().toString(36)}`;
    this.parser.reset();
    this.decoder = new StringDecoder('utf8');
    this.rawLog = '';
    this.terminalHistory = '';
    this.services = makeInitialServices();
    this.volumes = makeInitialVolumes();
    this.shPid = null;
    this.shPrevPid = null;
    this.shRecoveryMs = null;
    this.shRestartCount = 0;
    this.shVerified = false;
    this.ready = false;
    this.bootMs = null;
    this.bootedAt = Date.now();
    this.busy = true;
    this.busyLabel = `启动 ${arch === 'riscv' ? 'RV64' : 'LA64'} (${this.cpus} 核) QEMU...`;
    this.queue = Promise.resolve();
    this.suppressTerminal = false;
    this.hasDirtyUserStdin = false;
    this.userLineBuf = '';
    this.streamLineRem = '';
    this.activeLineListener = null;
    this.pendingKillStart.clear();

    this.emit('terminal_reset', { arch, reason });
    this.emitSnapshot();

    const { fsImg } = this.checkPrebuiltExists(arch);
    const tmpImg = path.join(
      os.tmpdir(),
      `xv6-web-${arch}-${process.pid}-${Date.now()}-${myGen}.img`
    );
    copyDiskImageIsolated(fsImg, tmpImg);
    this.tmpFsImg = tmpImg;

    const srcDir = path.join(this.repoRoot, 'src');
    const bootStart = performance.now();

    // Spawn detached so PGID negation (-pgid) kills make + qemu children together.
    const child = spawn(
      'make',
      ['-s', `ARCH=${arch}`, `CPUS=${this.cpus}`, `FSIMG=${tmpImg}`, 'qemu-prebuilt'],
      {
        cwd: srcDir,
        detached: true,
        stdio: ['pipe', 'pipe', 'pipe'],
      }
    );
    this.proc = child;

    const onChunk = (buf: Buffer) => {
      // Guard stdout/exit callbacks by generation so torn-down sessions cannot clobber a new boot.
      if (myGen !== this.generation) return;
      const text = this.decoder.write(buf);
      if (!text) return;
      const nowMs = performance.now();
      this.rawLog += text;
      if (this.activeLineListener) {
        const combined = (this.streamLineRem + text)
          .replace(/\r\n/g, '\n')
          .replace(/\r/g, '\n');
        const lines = combined.split('\n');
        this.streamLineRem = lines.pop() ?? '';
        for (const ln of lines) {
          this.activeLineListener(ln, nowMs);
        }
      }
      const events = this.parser.feed(text);
      for (const ev of events) {
        this.handleTelemetryEvent(ev);
      }
      this.appendTerminal(text);
      this.notifyOutputWaiters();
    };

    child.stdout?.on('data', onChunk);
    child.stderr?.on('data', onChunk);
    child.on('exit', (code, sig) => {
      if (myGen !== this.generation) return;
      this.ready = false;
      this.busy = false;
      this.busyLabel = null;
      this.rejectAllWaiters(`QEMU exited (code=${code}, sig=${sig})`);
      this.emitSnapshot();
    });

    try {
      await this.waitForPromptSince(0, 15000, 60);
      this.bootMs = Math.round(performance.now() - bootStart);

      // One-time silent Ctrl-P probe at cold boot to read real kernel PIDs
      // without cluttering the clean boot terminal.
      await this.silentProcdumpProbe();

      for (const id of ALL_SERVICES) {
        if (this.services[id].status === 'booting' && this.services[id].pid !== null) {
          this.services[id].status = 'healthy';
        }
      }

      this.ready = true;
      this.busy = false;
      this.busyLabel = null;
      this.emitSnapshot();
      return this.getSnapshot();
    } catch (err) {
      this.busy = false;
      this.busyLabel = null;
      this.emitSnapshot();
      throw err;
    }
  }

  // Suppress terminal echo while running `ps`; require `init` row before mutating state.
  private async silentProcdumpProbe(): Promise<boolean> {
    if (!this.proc?.stdin || this.proc.killed || this.proc.stdin.destroyed) {
      return false;
    }
    // `ps` runs in userland via sh -> vfsd/consoled/uartd + procd/init; if any
    // console-plane service is fused, `ps` cannot be executed over the UART.
    if (
      this.services.vfsd.status === 'fused' ||
      this.services.consoled.status === 'fused' ||
      this.services.uartd.status === 'fused' ||
      this.services.procd.status === 'fused'
    ) {
      return false;
    }

    const beforeLen = this.rawLog.length;
    const collector = {
      services: new Map<ServiceId, { pid: number; procState: string }>(),
      shPid: null as number | null,
    };
    this.probeCollector = collector;
    this.suppressTerminal = true;
    try {
      this.proc.stdin.write('ps\n');
      const deadline = Date.now() + 2000;
      let lastLen = beforeLen;
      let quietSince: number | null = null;
      while (Date.now() < deadline) {
        await this.waitForOutputTick(30);
        const curLen = this.rawLog.length;
        if (curLen !== lastLen) {
          lastLen = curLen;
          quietSince = null;
          continue;
        }
        const hasInit = collector.services.has('init');
        const tail = this.rawLog.slice(beforeLen);
        const hasPrompt = hasInit && /\$ $/.test(tail);
        if (lastLen > beforeLen) {
          if (quietSince === null) quietSince = Date.now();
          if (
            (hasPrompt && Date.now() - quietSince >= 35) ||
            (hasInit && Date.now() - quietSince >= 220) ||
            (!hasInit && Date.now() - quietSince >= 350)
          ) {
            break;
          }
        }
      }

      if (!collector.services.has('init')) {
        return false;
      }

      // Reconcile every service against the authoritative init/procd `ps` listing.
      for (const id of ALL_SERVICES) {
        const seen = collector.services.get(id);
        const svc = this.services[id];
        if (seen) {
          svc.pid = seen.pid;
          svc.procState = seen.procState;
          if (PROTECTED_SERVICES.has(id)) {
            svc.status = svc.verified ? 'protected' : 'healthy';
          } else {
            svc.status = 'healthy';
          }
        } else {
          svc.pid = null;
          svc.procState = 'closed';
          svc.status = 'fused';
        }
      }
      if (collector.shPid !== null) {
        this.shPid = collector.shPid;
      }
      this.emitSnapshot();
      return true;
    } finally {
      this.probeCollector = null;
      this.suppressTerminal = false;
    }
  }

  async stop(): Promise<void> {
    return this.runLifecycle(() => this.stopLocked());
  }

  private async stopLocked(): Promise<void> {
    this.generation += 1;
    this.ready = false;
    this.hasDirtyUserStdin = false;
    this.userLineBuf = '';
    this.streamLineRem = '';
    this.activeLineListener = null;
    this.decoder = new StringDecoder('utf8');
    this.rejectAllWaiters('Session stopped');

    const child = this.proc;
    this.proc = null;

    if (child && child.pid) {
      // Try QEMU monitor quit (\x01x), then escalate SIGTERM -> SIGKILL across -pgid.
      const pgid = child.pid;
      try {
        if (child.stdin && !child.stdin.destroyed) {
          child.stdin.write('\x01x');
        }
      } catch {
        // ignore broken pipe
      }
      await sleep(120);
      try {
        process.kill(-pgid, 'SIGTERM');
      } catch {
        // already dead
      }
      await sleep(200);
      try {
        process.kill(-pgid, 'SIGKILL');
      } catch {
        // already dead
      }
    }

    const tmp = this.tmpFsImg;
    this.tmpFsImg = null;
    if (tmp) {
      try {
        fs.unlinkSync(tmp);
      } catch {
        // already removed
      }
    }
  }

  // ---- Single-Flight Queue & UART Pacing ----

  private enqueue<T>(label: string, task: () => Promise<T>): Promise<T> {
    const enqueueGen = this.generation;
    const run = async (): Promise<T> => {
      if (this.generation !== enqueueGen || !this.ready || !this.proc?.stdin) {
        throw new Error('QEMU session is not ready');
      }
      this.busy = true;
      this.busyLabel = label;
      this.emitSnapshot();
      try {
        return await task();
      } finally {
        if (this.generation === enqueueGen) {
          this.busy = false;
          this.busyLabel = null;
          // Trim rawLog safely when completely idle so long-running sessions never grow unboundedly.
          if (this.eventWaiters.length === 0 && this.rawLog.length > 256 * 1024) {
            this.rawLog = this.rawLog.slice(-32 * 1024);
          }
          this.emitSnapshot();
        }
      }
    };

    // Advance the chain even on failure so later queued commands still run.
    const resultPromise = this.queue.then(run, run);
    this.queue = resultPromise.then(
      () => undefined,
      () => undefined
    );
    return resultPromise;
  }

  private async writeChunked(text: string): Promise<void> {
    const stdin = this.proc?.stdin;
    if (!stdin || stdin.destroyed) {
      throw new Error('QEMU stdin is closed');
    }
    // Strip Ctrl-A (\x01) so neither /api/exec nor /api/fs/write can ever
    // trigger QEMU's monitor escape sequence (\x01 x).
    const safeText = text.replace(/\x01/g, '');
    const buf = Buffer.from(safeText, 'utf8');
    for (let off = 0; off < buf.length; off += UART_CHUNK_BYTES) {
      const slice = buf.subarray(off, Math.min(buf.length, off + UART_CHUNK_BYTES));
      stdin.write(slice);
      if (off + UART_CHUNK_BYTES < buf.length) {
        await sleep(UART_CHUNK_DELAY_MS);
      }
    }
  }

  // Flush partial interactive input with Ctrl-U before sending programmatic commands.
  private async clearDirtyStdinLine(): Promise<void> {
    this.userLineBuf = '';
    if (!this.hasDirtyUserStdin) return;
    this.hasDirtyUserStdin = false;
    const stdin = this.proc?.stdin;
    if (!stdin || stdin.destroyed) return;
    // Ctrl-U clears uncommitted canonical input in consoled without executing it.
    stdin.write('\x15');
    await sleep(30);
  }

  // Wait until output after startOffset ends with "$ " and stays idle for quietMs.
  private async waitForPromptSince(
    startOffset: number,
    timeoutMs: number,
    quietMs = 80
  ): Promise<string> {
    const deadline = Date.now() + timeoutMs;
    let lastLen = this.rawLog.length;
    let quietSince: number | null = null;

    while (Date.now() < deadline) {
      if (!this.proc || this.proc.exitCode !== null) {
        throw new Error('QEMU process exited unexpectedly');
      }
      const slice = this.rawLog.slice(startOffset);
      const curLen = this.rawLog.length;
      if (curLen !== lastLen) {
        lastLen = curLen;
        quietSince = null;
        await this.waitForOutputTick(50);
        continue;
      }

      // xv6 sh.c writes exact 2-byte prompt "$ "; requiring the trailing space
      // prevents false prompt matches on command output ending with '$'.
      if (slice.length > 0 && /\$ $/.test(slice)) {
        if (quietSince === null) quietSince = Date.now();
        if (Date.now() - quietSince >= quietMs) {
          return slice;
        }
      }
      await this.waitForOutputTick(40);
    }

    throw new Error(`Timed out waiting for xv6 shell prompt (${timeoutMs}ms)`);
  }

  private assertConsolePlaneAlive(): void {
    const dead = (['vfsd', 'consoled', 'uartd'] as const).filter(
      (id) => this.services[id].status === 'fused'
    );
    if (dead.length > 0) {
      throw new Error(
        `${dead.join(', ')} 端点已熔断关闭，终端会话不可用，请点击右下角 RESET 恢复`
      );
    }
  }

  async execCommand(
    command: string,
    opts?: {
      timeoutMs?: number;
      label?: string;
      quietMs?: number;
      syncProcsAfter?: boolean;
      resetNonRootMountsAfter?: boolean;
      preserveTrailingNewline?: boolean;
      onLine?: (line: string, nowMs: number) => void;
    }
  ): Promise<ExecCommandResult> {
    const cleanCmd = command.replace(/[\r\n\x01]+/g, ' ').trim();
    if (!cleanCmd) {
      throw new Error('Empty command');
    }
    return this.enqueue(opts?.label ?? cleanCmd, async () => {
      this.assertConsolePlaneAlive();
      await this.clearDirtyStdinLine();
      this.emitCommandRelay(cleanCmd);
      const t0 = performance.now();
      const startOff = this.rawLog.length;
      if (opts?.onLine) {
        this.streamLineRem = '';
        this.activeLineListener = opts.onLine;
      }
      let raw: string;
      try {
        await this.writeChunked(cleanCmd + '\n');
        raw = await this.waitForPromptSince(
          startOff,
          opts?.timeoutMs ?? 20000,
          opts?.quietMs ?? 90
        );
      } finally {
        if (opts?.onLine) {
          this.activeLineListener = null;
          this.streamLineRem = '';
        }
      }
      const wallMs = Math.round(performance.now() - t0);

      if (opts?.resetNonRootMountsAfter) {
        this.volumes.ext2.mounted = false;
        this.volumes.fat32.mounted = false;
        this.emitSnapshot();
      }
      if (
        opts?.syncProcsAfter ||
        raw.includes('init: restarted ') ||
        raw.includes('crash loop detected') ||
        raw.includes('init: starting sh')
      ) {
        await this.silentProcdumpProbe();
      }

      return {
        raw,
        body: extractCommandBody(raw, cleanCmd, {
          preserveTrailingNewline: opts?.preserveTrailingNewline,
        }),
        wallMs,
      };
    });
  }

  async writeFileViaCat(pathStr: string, content: string): Promise<ExecCommandResult> {
    // Reject control bytes intercepted by consoled line discipline (\x00, \x04 EOF,
    // \x08/\x7f BS, \x10 Ctrl-P, \x15 Ctrl-U) or QEMU monitor (\x01) before touching stdin.
    if (/[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]/.test(content)) {
      throw new Error('文本内容包含不可写入终端行规程的控制字符（如 NUL/Ctrl-A/Ctrl-D/Ctrl-P/Ctrl-U）');
    }

    return this.enqueue(`写入 ${pathStr}`, async () => {
      this.assertConsolePlaneAlive();
      await this.clearDirtyStdinLine();
      this.emitCommandRelay(`cat > ${pathStr}`);
      const t0 = performance.now();
      const startOff = this.rawLog.length;
      const cmd = `cat > ${pathStr}`;
      await this.writeChunked(cmd + '\n');
      await sleep(160);

      // Abort BEFORE streaming file content if sh failed to open target path
      // or failed to exec cat, preventing file content from running as shell commands.
      const afterStart = this.rawLog.slice(startOff);
      if (
        /(?:open .+ failed|exec cat failed)/.test(afterStart) ||
        /\$ $/.test(afterStart)
      ) {
        const errBody = extractCommandBody(afterStart, cmd).trim();
        throw new Error(errBody || `无法打开目标路径写入：${pathStr}`);
      }

      // Stream payload line-by-line / chunked to respect UART FIFO and consoled's
      // 512B canonical line buffer.
      const normalized = content.replace(/\r\n/g, '\n').replace(/\r/g, '\n');
      if (normalized.length > 0) {
        const lines = normalized.split('\n');
        for (let i = 0; i < lines.length; i++) {
          const isLast = i === lines.length - 1;
          const piece = isLast ? lines[i] : lines[i] + '\n';
          if (piece.length > 0) {
            await this.writeChunked(piece);
            await sleep(25);
          }
        }
      }

      // consoled.c keeps a single Ctrl-D in console_buf after flushing any partial
      // line so cat's subsequent read(0) immediately observes 0-byte EOF and exits.
      // Sending a second Ctrl-D would leak into sh's getcmd() and kill the shell.
      this.proc?.stdin?.write('\x04');

      const raw = await this.waitForPromptSince(startOff, 15000, 100);
      if (raw.includes('init: starting sh')) {
        await this.silentProcdumpProbe();
      }
      const body = extractCommandBody(raw, cmd);
      if (/(?:open .+ failed|cat: (?:write|read) error|exec cat failed)/.test(body)) {
        throw new Error(body.trim());
      }
      return {
        raw,
        body,
        wallMs: Math.round(performance.now() - t0),
      };
    });
  }

  private inboundEdgesFor(service: ServiceId): string[] {
    switch (service) {
      case 'init':
        return ['init-procd', 'init-vfsd'];
      case 'procd':
        return ['sh-procd', 'init-procd'];
      case 'timerd':
        return ['sh-timerd', 'timerd-kernel'];
      case 'vfsd':
        return ['sh-vfsd', 'procd-vfsd'];
      case 'xv6fsd':
        return ['vfsd-xv6fsd'];
      case 'ext2d':
        return ['vfsd-ext2d'];
      case 'fat32d':
        return ['vfsd-fat32d'];
      case 'consoled':
        return ['vfsd-consoled'];
      case 'virtio_diskd':
        return ['xv6fsd-virtio', 'ext2d-virtio', 'fat32d-virtio'];
      case 'uartd':
        return ['consoled-uartd'];
    }
  }

  private async waitForConsoleShellSettle(
    service: ServiceId,
    startOff: number,
    shStartedPromise: Promise<number | null>
  ): Promise<void> {
    if (service === 'vfsd') {
      // Killing vfsd always invalidates the existing sh FD table, so init always
      // prints `init: starting sh` followed by a fresh `$ ` prompt.
      const shOff = await shStartedPromise;
      await this.waitForPromptSince(shOff ?? startOff, 8000, 90);
      await this.silentProcdumpProbe();
      return;
    }

    if (service === 'consoled' || service === 'uartd') {
      // Killing consoled/uartd usually causes sh's blocked read(0) to return EOF
      // and init to respawn sh (`init: starting sh\n$ `), though occasionally sh
      // survives if restart finishes before sh loops back to read(0). Handle both.
      const shOff = await Promise.race([
        shStartedPromise,
        sleep(450).then(() => null),
      ]);
      if (shOff !== null) {
        await this.waitForPromptSince(shOff, 6000, 90);
      } else {
        // Ensure any trailing prompt byte has drained cleanly
        await sleep(120);
      }
      await this.silentProcdumpProbe();
      return;
    }

    // Regular backend services (xv6fsd, ext2d, fat32d, virtio_diskd):
    // Wait briefly for sh's `$ ` prompt (which may arrive before or after init's
    // async restart notice) and let any immediate auto-remount settle.
    await sleep(100);
  }

  private markServiceFused(
    service: ServiceId,
    raw: string,
    knownOldPid?: number | null
  ): void {
    const svc = this.services[service];
    const oldPid = knownOldPid ?? svc.pid ?? svc.prevPid;
    this.pendingKillStart.delete(service);
    svc.prevPid = oldPid;
    svc.pid = null;
    svc.procState = 'closed';
    svc.status = 'fused';
    svc.lastEventAt = Date.now();
    svc.verified = true;

    if (service === 'ext2d' || service === 'vfsd') this.volumes.ext2.mounted = false;
    if (service === 'fat32d' || service === 'vfsd') this.volumes.fat32.mounted = false;

    this.emitPulse([`init-${service}`], 'dead', 'crash loop 熔断');
    this.emit('service_event', {
      event: 'fused',
      service,
      oldPid,
      newPid: null,
      recoveryMs: null,
      raw,
    });
    this.emitSnapshot();
  }

  /**
   * init.c suppresses the "crash loop detected, endpoint closed" printf when
   * console_alive() becomes false (i.e. when vfsd, consoled, or uartd itself
   * is the service being circuit-broken). Probe kernel proc[] via Ctrl-P to
   * detect vfsd absence authoritatively, or infer consoled/uartd fusion when
   * Ctrl-P produces zero UART output while QEMU remains alive.
   */
  private async detectSilentConsoleFuse(
    service: ServiceId,
    knownOldPid?: number | null
  ): Promise<boolean> {
    if (
      service !== 'vfsd' &&
      service !== 'consoled' &&
      service !== 'uartd'
    ) {
      return false;
    }
    if (!this.proc || this.proc.exitCode !== null) {
      return false;
    }

    // Probe with `ps` first to detect silent console-plane fusion when init suppresses logs.
    const oldPid = knownOldPid ?? this.services[service].pid;
    const synced = await this.silentProcdumpProbe();
    if (synced) {
      if (this.services[service].status === 'fused') {
        this.markServiceFused(
          service,
          `init: ${service} crash loop detected, endpoint closed (confirmed via ps)`,
          oldPid
        );
        return true;
      }
      return false;
    }

    if (service === 'vfsd' || service === 'consoled' || service === 'uartd') {
      this.markServiceFused(
        service,
        `init: ${service} crash loop detected, endpoint closed (console_alive=0)`,
        oldPid
      );
      return true;
    }
    return false;
  }

  async killShell(): Promise<KillResult> {
    return this.enqueue('终止 sh (用户态 Shell)', async () => {
      this.assertConsolePlaneAlive();
      await this.clearDirtyStdinLine();
      await this.silentProcdumpProbe();
      const oldPid = this.shPid;
      if (oldPid === null) {
        return {
          service: 'sh',
          outcome: 'error',
          oldPid: null,
          newPid: null,
          recoveryMs: null,
          message: '当前无活动交互 Shell，请点击 RESET 恢复',
          raw: '',
        };
      }

      const t0 = performance.now();
      const startOff = this.rawLog.length;
      this.emitPulse(['sh-vfsd'], 'dead', 'kill sh');

      const waitSh = this.waitForEvent(
        (ev) => ev.kind === 'sh_started',
        8000,
        'Timed out waiting for init: starting sh after killing sh'
      ).then(() => {
        const idx = this.rawLog.lastIndexOf('init: starting sh');
        return idx >= startOff ? idx : startOff;
      });

      await this.writeChunked(`kill ${oldPid}\n`);
      const shOff = await waitSh;
      await this.waitForPromptSince(shOff, 6000, 90);
      const recoveryMs = Math.max(1, Math.round(performance.now() - t0));
      await this.silentProcdumpProbe();

      this.shPrevPid = oldPid;
      this.shRecoveryMs = recoveryMs;
      this.shVerified = true;
      this.emitPulse(['init-vfsd', 'sh-vfsd'], 'init', `init → sh #${this.shPid ?? '?'}`);
      this.emit('service_event', {
        event: 'restarted',
        service: 'sh',
        oldPid,
        newPid: this.shPid,
        recoveryMs,
        raw: `init: starting sh (pid ${this.shPid ?? '?'})`,
      });
      this.emitSnapshot();

      return {
        service: 'sh',
        outcome: 'restarted',
        oldPid,
        newPid: this.shPid,
        recoveryMs,
        message: `sh PID ${oldPid} → ${this.shPid ?? '?'}（${recoveryMs} ms 由 init 重建）`,
        raw: this.rawLog.slice(startOff),
      };
    });
  }

  async killService(service: ServiceId): Promise<KillResult> {
    return this.enqueue(`终止 ${service}`, async () => {
      if (service !== 'init' && this.services[service].status === 'fused') {
        return {
          service,
          outcome: 'fused',
          oldPid: this.services[service].prevPid,
          newPid: null,
          recoveryMs: null,
          message: `${service} 端点已熔断关闭，请点击 RESET 恢复`,
          raw: '',
        };
      }
      this.assertConsolePlaneAlive();
      await this.clearDirtyStdinLine();
      // Reconcile PIDs directly from kernel proc[] before killing so prior tests
      // or manual terminal commands can never cause a stale-PID kill.
      await this.silentProcdumpProbe();

      const svc = this.services[service];
      if (PROTECTED_SERVICES.has(service)) {
        const targetPid = service === 'init' ? 1 : (svc.pid ?? 2);
        const startOff = this.rawLog.length;
        this.emitRecoveryStep(service, 0, 3, `收到 kill ${targetPid}`);
        await this.writeChunked(`kill ${targetPid}\n`);
        const raw = await this.waitForPromptSince(startOff, 5000, 80);
        this.emitRecoveryStep(service, 1, 3, 'kkill() TCB 判据拦截');
        await sleep(80);
        this.emitRecoveryStep(
          service,
          2,
          3,
          `返回 -1 保持原 PID ${targetPid}`
        );

        svc.status = 'protected';
        svc.verified = true;
        svc.lastEventAt = Date.now();
        this.emitPulse(
          service === 'init' ? ['init-procd'] : ['sh-procd', 'procd-init'],
          'init',
          service === 'init' ? 'PID 1 防杀保护' : `procd #${targetPid} 防杀保护`
        );
        this.emit('service_event', {
          event: 'protected',
          service,
          oldPid: targetPid,
          newPid: targetPid,
          recoveryMs: null,
          raw: `kkill(${targetPid}) rejected by kernel`,
        });
        this.emitSnapshot();
        return {
          service,
          outcome: 'protected',
          oldPid: targetPid,
          newPid: targetPid,
          recoveryMs: null,
          message:
            service === 'init'
              ? '内核 kkill() 显式拒绝终止 PID 1，监管根进程纹丝不动'
              : `内核 kkill() 显式拒绝终止 procd (PID ${targetPid} · SYSCALL_MASK_PM)，守护用户态控制面 TCB`,
          raw,
        };
      }

      if (svc.status === 'fused' || svc.pid === null) {
        return {
          service,
          outcome: 'fused',
          oldPid: svc.prevPid,
          newPid: null,
          recoveryMs: null,
          message: `${service} 端点已熔断关闭，请点击 RESET 恢复`,
          raw: '',
        };
      }

      const targetPid = svc.pid;
      const startOff = this.rawLog.length;
      svc.status = 'recovering';
      this.pendingKillStart.set(service, performance.now());
      this.emitSnapshot();

      const totalSteps = service === 'vfsd' || service === 'xv6fsd' ? 5 : 4;
      this.emitPulse(this.inboundEdgesFor(service), 'dead', 'EIPC_DEAD');
      this.emitRecoveryStep(service, 0, totalSteps, 'EIPC_DEAD');
      if (service === 'virtio_diskd') {
        this.emitPulse(['virtio-kernel'], 'dma', 'DMA 静默 ✓');
        this.emitRecoveryStep(service, 1, totalSteps, 'DMA 静默');
      } else if (service === 'uartd') {
        this.emitPulse(['uartd-kernel'], 'dma', '回收 UART0_IRQ');
        this.emitRecoveryStep(service, 1, totalSteps, '回收 IRQ & MMIO');
      } else if (service === 'timerd') {
        this.emitPulse(['timerd-kernel'], 'dma', '解绑 SYS_timer_ctl');
        this.emitRecoveryStep(service, 1, totalSteps, '0-tick 即刻重启');
      }

      const shStartedPromise: Promise<number | null> =
        service === 'vfsd' || service === 'consoled' || service === 'uartd'
          ? this.waitForEvent(
              (ev) => ev.kind === 'sh_started',
              service === 'vfsd' ? 10000 : 3000,
              `Timed out waiting for init: starting sh after ${service} restart`
            )
              .then(() => {
                const idx = this.rawLog.lastIndexOf('init: starting sh');
                return idx >= startOff ? idx : startOff;
              })
              .catch(() => null)
          : Promise.resolve(null);

      // Shorter timeout for console-plane services since init silences logs when fused.
      const isConsolePlane =
        service === 'vfsd' || service === 'consoled' || service === 'uartd';
      const waitRestartOrFuse = this.waitForEvent(
        (ev) =>
          (ev.kind === 'service_restarted' && ev.service === service) ||
          (ev.kind === 'service_fused' && ev.service === service),
        isConsolePlane ? 4000 : 8000,
        `Timed out waiting for ${service} recovery`
      );

      try {
        await this.writeChunked(`kill ${targetPid}\n`);
        const ev = await waitRestartOrFuse;

        if (ev.kind === 'service_fused') {
          await sleep(100);
          return {
            service,
            outcome: 'fused',
            oldPid: targetPid,
            newPid: null,
            recoveryMs: null,
            message: `${service} 触发崩溃循环熔断，监管端点已关闭`,
            raw: this.rawLog.slice(startOff),
          };
        }

        this.emitRecoveryStep(service, 2, totalSteps, 'init 原位重启');
        await this.waitForConsoleShellSettle(service, startOff, shStartedPromise);
        this.emitRecoveryStep(
          service,
          totalSteps - 1,
          totalSteps,
          service === 'vfsd' ? '拉起新 sh' : 'PING 上线就绪'
        );

        const updated = this.services[service];
        return {
          service,
          outcome: 'restarted',
          oldPid: targetPid,
          newPid: updated.pid,
          recoveryMs: updated.lastRecoveryMs,
          message: `${service} PID ${targetPid} → ${updated.pid}（${updated.lastRecoveryMs ?? 0} ms 自愈）`,
          raw: this.rawLog.slice(startOff),
        };
      } catch (err) {
        // init.c suppresses the crash-loop log when console_alive() turns false.
        if (await this.detectSilentConsoleFuse(service, targetPid)) {
          return {
            service,
            outcome: 'fused',
            oldPid: targetPid,
            newPid: null,
            recoveryMs: null,
            message: `${service} 触发崩溃循环熔断，监管端点已关闭（终端链路已断开，请点击 RESET 恢复）`,
            raw: this.rawLog.slice(startOff),
          };
        }
        // Never leave a service stuck in `recovering` if anything timed out.
        this.pendingKillStart.delete(service);
        const synced = await this.silentProcdumpProbe();
        if (!synced && this.services[service].status === 'recovering') {
          this.services[service].status =
            this.services[service].pid !== null ? 'healthy' : 'fused';
          this.emitSnapshot();
        }
        throw err;
      }
    });
  }

  async crashLoopService(service: ServiceId): Promise<CrashLoopResult> {
    if (service === 'init') {
      throw new Error('PID 1 (init) 受内核 kkill() 硬保护，无法触发崩溃循环熔断');
    }
    if (service === 'procd') {
      throw new Error('procd (Tier 105 · SYSCALL_MASK_PM) 受内核 kkill() 防杀保护，无法触发崩溃循环熔断');
    }

    return this.enqueue(`连杀熔断 ${service}`, async () => {
      if (this.services[service].status === 'fused') {
        return {
          service,
          fused: true,
          attempts: 0,
          pids: [],
          elapsedMs: 0,
          message: `${service} 端点已熔断关闭，请点击 RESET 恢复`,
          raw: '',
        };
      }
      this.assertConsolePlaneAlive();
      await this.clearDirtyStdinLine();
      await this.silentProcdumpProbe();

      const t0 = performance.now();
      const startOff = this.rawLog.length;
      const pids: number[] = [];
      let attempts = 0;
      const isConsolePlane =
        service === 'vfsd' || service === 'consoled' || service === 'uartd';

      try {
        for (let round = 0; round < 7; round++) {
          const svc = this.services[service];
          if (svc.status === 'fused' || svc.pid === null) {
            return {
              service,
              fused: true,
              attempts,
              pids,
              elapsedMs: Math.round(performance.now() - t0),
              message: `${service} 在连续 ${attempts} 次强杀后触发熔断，监管端点已关闭`,
              raw: this.rawLog.slice(startOff),
            };
          }

          const pid = svc.pid;
          pids.push(pid);
          attempts += 1;
          this.pendingKillStart.set(service, performance.now());
          this.emitPulse(this.inboundEdgesFor(service), 'dead', `连杀 #${attempts}`);

          const roundOff = this.rawLog.length;
          const shStartedPromise: Promise<number | null> = isConsolePlane
            ? this.waitForEvent(
                (e) => e.kind === 'sh_started',
                service === 'vfsd' ? 6000 : 2500,
                `Timed out waiting for sh during ${service} crash-loop`
              )
                .then(() => {
                  const idx = this.rawLog.lastIndexOf('init: starting sh');
                  return idx >= roundOff ? idx : roundOff;
                })
                .catch(() => null)
            : Promise.resolve(null);

          const waiter = this.waitForEvent(
            (ev) =>
              (ev.kind === 'service_restarted' && ev.service === service) ||
              (ev.kind === 'service_fused' && ev.service === service),
            isConsolePlane ? 3200 : 6000,
            `Crash-loop round ${attempts} timed out for ${service}`
          );

          await this.writeChunked(`kill ${pid}\n`);
          let ev: TelemetryEvent;
          try {
            ev = await waiter;
          } catch (roundErr) {
            if (await this.detectSilentConsoleFuse(service, pid)) {
              return {
                service,
                fused: true,
                attempts,
                pids,
                elapsedMs: Math.round(performance.now() - t0),
                message: `${service} 5秒窗连杀 ${attempts} 次触发熔断（端点已关闭，终端链路断开，请点击 RESET 恢复）`,
                raw: this.rawLog.slice(startOff),
              };
            }
            throw roundErr;
          }

          if (ev.kind === 'service_fused') {
            await sleep(100);
            return {
              service,
              fused: true,
              attempts,
              pids,
              elapsedMs: Math.round(performance.now() - t0),
              message: `${service} 5秒窗连杀 ${attempts} 次触发熔断（crash loop detected, endpoint closed）`,
              raw: this.rawLog.slice(startOff),
            };
          }

          if (isConsolePlane) {
            const shOff = await Promise.race([
              shStartedPromise,
              sleep(service === 'vfsd' ? 6000 : 400).then(() => null),
            ]);
            if (shOff !== null) {
              await this.waitForPromptSince(shOff, 5000, 80);
            } else {
              await sleep(100);
            }
          } else {
            await sleep(45);
          }
        }

        return {
          service,
          fused: this.getSnapshot().services[service].status === 'fused',
          attempts,
          pids,
          elapsedMs: Math.round(performance.now() - t0),
          message: `已完成 ${attempts} 次连续强杀`,
          raw: this.rawLog.slice(startOff),
        };
      } catch (err) {
        await this.silentProcdumpProbe();
        throw err;
      } finally {
        this.pendingKillStart.delete(service);
      }
    });
  }

  /**
   * Kill all 8 restartable user-space daemon services in a single `kill <p1> ... <p8>`
   * command, leaving only the pure microkernel, PID 1 (init), and procd (user-space TCB),
   * then wait for init to respawn the full 8-daemon stack and a fresh interactive shell.
   */
  async avalancheKillAll(): Promise<AvalancheResult> {
    return this.enqueue('全服务雪崩自愈 (kill 全 8 可重启服务)', async () => {
      await this.clearDirtyStdinLine();
      await this.silentProcdumpProbe();

      const fusedOrMissing = DAEMON_SERVICES.filter(
        (id) => this.services[id].status === 'fused' || this.services[id].pid === null
      );
      if (fusedOrMissing.length > 0) {
        throw new Error(
          `${fusedOrMissing.join(', ')} 处于熔断/未运行态，请先点击 RESET 恢复 8/8 可重启服务后再执行全服务雪崩自愈`
        );
      }

      const oldPids = new Map<Exclude<ServiceId, 'init' | 'procd'>, number>();
      const oldRestarts = new Map<Exclude<ServiceId, 'init' | 'procd'>, number>();
      const pidList: number[] = [];
      for (const id of DAEMON_SERVICES) {
        const pid = this.services[id].pid!;
        oldPids.set(id, pid);
        oldRestarts.set(id, this.services[id].restartCount);
        pidList.push(pid);
      }
      const oldShPid = this.shPid;
      const command = `kill ${pidList.join(' ')}`;

      const t0 = performance.now();
      const startOff = this.rawLog.length;

      for (const id of DAEMON_SERVICES) {
        this.services[id].status = 'recovering';
        this.pendingKillStart.set(id, t0);
      }
      this.emitSnapshot();

      this.emitPulse(
        [
          'sh-vfsd',
          'sh-timerd',
          'vfsd-xv6fsd',
          'vfsd-ext2d',
          'vfsd-fat32d',
          'vfsd-consoled',
          'xv6fsd-virtio',
          'ext2d-virtio',
          'fat32d-virtio',
          'consoled-uartd',
        ],
        'dead',
        '8 服务同时强杀'
      );
      this.emitPulse(
        ['virtio-kernel', 'uartd-kernel', 'timerd-kernel'],
        'dma',
        'DMA 静默 + IRQ/Timer 回收 ✓'
      );
      this.emit('avalanche_event', {
        phase: 'started',
        killedCount: DAEMON_SERVICES.length,
        recoveredCount: 0,
        elapsedMs: null,
        command,
      });

      const waitSh = this.waitForEvent(
        (ev) => ev.kind === 'sh_started',
        18000,
        'Timed out waiting for init to respawn all 8 services and sh'
      ).then(() => {
        const idx = this.rawLog.lastIndexOf('init: starting sh');
        return idx >= startOff ? idx : startOff;
      });

      try {
        await this.writeChunked(command + '\n');
        const shOff = await waitSh;
        await this.waitForPromptSince(shOff, 10000, 100);
        const elapsedMs = Math.max(1, Math.round(performance.now() - t0));

        await this.silentProcdumpProbe();

        // Because init.c suppresses per-service restart logs while console_alive()
        // is false (until vfsd returns), reconcile all 8 daemons' prevPid,
        // restartCount, lastRecoveryMs, and verified state directly from `ps`.
        const nowTs = Date.now();
        const deltas: AvalancheServiceDelta[] = [];
        let recoveredCount = 0;

        for (const id of DAEMON_SERVICES) {
          this.pendingKillStart.delete(id);
          const svc = this.services[id];
          const oldPid = oldPids.get(id) ?? null;
          const newPid = svc.pid;
          if (newPid !== null && newPid !== oldPid && svc.status !== 'fused') {
            recoveredCount += 1;
            svc.prevPid = oldPid;
            svc.status = 'healthy';
            svc.lastRecoveryMs = elapsedMs;
            svc.lastEventAt = nowTs;
            svc.verified = true;
            if (svc.restartCount === (oldRestarts.get(id) ?? 0)) {
              svc.restartCount += 1;
            }
          }
          deltas.push({
            service: id,
            oldPid,
            newPid,
            status: svc.status,
          });
        }

        if (this.shPid !== null && this.shPid !== oldShPid) {
          this.shPrevPid = oldShPid;
          this.shRecoveryMs = elapsedMs;
          this.shVerified = true;
        }
        this.volumes.ext2.mounted = false;
        this.volumes.fat32.mounted = false;

        this.emitPulse(
          [
            'init-vfsd',
            'init-xv6fsd',
            'init-ext2d',
            'init-fat32d',
            'init-consoled',
            'init-virtio_diskd',
            'init-uartd',
            'init-timerd',
            'sh-vfsd',
          ],
          'init',
          `PID 1 全员拉起 ${recoveredCount}/${DAEMON_SERVICES.length} ✓`
        );
        this.emit('avalanche_event', {
          phase: 'recovered',
          killedCount: DAEMON_SERVICES.length,
          recoveredCount,
          elapsedMs,
          command,
        });
        this.emitSnapshot();

        const newShPid = this.shPid;
        const message =
          recoveredCount === DAEMON_SERVICES.length
            ? `全服务雪崩自愈完成：8/8 可重启服务 + sh (${oldShPid ?? '?'} → ${newShPid ?? '?'}) 全部由 PID 1 自动重建（${elapsedMs} ms，init + procd TCB 全程在线）`
            : `雪崩自愈结束：已恢复 ${recoveredCount}/${DAEMON_SERVICES.length} 服务（${elapsedMs} ms）`;

        return {
          command,
          killedCount: DAEMON_SERVICES.length,
          recoveredCount,
          elapsedMs,
          oldShPid,
          newShPid,
          services: deltas,
          message,
          raw: this.rawLog.slice(startOff),
        };
      } catch (err) {
        // Ensure no daemon stays stuck in `recovering` if avalanche throws.
        for (const id of DAEMON_SERVICES) {
          this.pendingKillStart.delete(id);
        }
        const synced = await this.silentProcdumpProbe();
        if (!synced) {
          for (const id of DAEMON_SERVICES) {
            if (this.services[id].status === 'recovering') {
              this.services[id].status =
                this.services[id].pid !== null ? 'healthy' : 'fused';
            }
          }
          this.emitSnapshot();
        }
        throw err;
      }
    });
  }

  sendRawStdin(data: string): void {
    if (!this.proc?.stdin || this.proc.stdin.destroyed || this.busy) return;
    // Strip Ctrl-A (\x01) so interactive terminal users cannot accidentally
    // invoke QEMU's monitor escape sequence (\x01 x).
    const safe = data.replace(/\x01/g, '');
    if (!safe) return;

    let submittedCmd: string | null = null;
    // Strip ANSI CSI/SS3 escape sequences (e.g. arrow keys `\x1b[A`) only from
    // our local command-tracking buffer so they do not pollute relay inference.
    const cleanedForBuf = safe.replace(/\x1b(?:\[[0-9;?]*[A-Za-z~]|O[A-Za-z])/g, '');
    for (const ch of cleanedForBuf) {
      if (ch === '\r' || ch === '\n') {
        const cmd = this.userLineBuf.trim();
        this.userLineBuf = '';
        if (cmd) submittedCmd = cmd;
      } else if (ch === '\x15' || ch === '\x04' || ch === '\x03') {
        this.userLineBuf = '';
      } else if (ch === '\x7f' || ch === '\x08') {
        this.userLineBuf = this.userLineBuf.slice(0, -1);
      } else if (ch >= ' ') {
        if (this.userLineBuf.length < 480) {
          this.userLineBuf += ch;
        }
      }
    }

    if (/[\r\n\x15\x04]$/.test(safe)) {
      this.hasDirtyUserStdin = false;
    } else if (safe !== '\x10') {
      this.hasDirtyUserStdin = true;
    }
    this.proc.stdin.write(safe);

    if (submittedCmd) {
      this.emitCommandRelay(submittedCmd);
    } else {
      this.emitPulse(['uartd-consoled'], 'notify', 'CAP_N RX ↑');
    }
  }

  sendCtrlP(): void {
    if (!this.proc?.stdin || this.proc.stdin.destroyed || this.busy) return;
    if (
      this.services.vfsd.status === 'fused' ||
      this.services.consoled.status === 'fused' ||
      this.services.uartd.status === 'fused'
    ) {
      return;
    }
    this.proc.stdin.write('ps\n');
    this.emitCommandRelay('ps');
  }
}
