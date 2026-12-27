// SPDX-License-Identifier: BSD-2-Clause
// HTTP + WebSocket bridge server for the HN-xv6 Dual-Arch Microkernel Web Console.

import http, { type IncomingMessage, type ServerResponse } from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { WebSocket, WebSocketServer } from 'ws';
import {
  ARCH_PROFILES,
  BENCHMARK_BASELINES,
  INVARIANT_TESTS,
} from '../shared/catalog.js';
import {
  DEFAULT_CPU_COUNT,
  MAX_CPU_COUNT,
  MIN_CPU_COUNT,
  type Arch,
  type BenchResult,
  type ClientWsMessage,
  type InvariantResult,
  type InvariantTestId,
  type IpcLabCaseId,
  type IpcLabCaseResult,
  type ServerWsMessage,
  type ServiceId,
  type VolumeId,
} from '../shared/protocol.js';
import { FsBridge } from './fs-bridge.js';
import { readKernelMetrics } from './kernel-metrics.js';
import { QemuSession } from './qemu-session.js';
import { readRepoSource, SourceAccessError } from './source-reader.js';
import {
  createIpcDemoLineTimings,
  isIpcLabCaseId,
  isServiceId,
  parseInvariantOutput,
  parseIpcDemoOutput,
  parseVfsBenchOutput,
  recordIpcDemoTimingLine,
} from './telemetry-parser.js';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);

// Resolve repo root from either web/server/ (tsx) or web/dist-server/server/ (compiled)
function resolvePaths(): { repoRoot: string; webRoot: string } {
  let cur = __dirname;
  for (let i = 0; i < 6; i++) {
    if (fs.existsSync(path.join(cur, 'src', 'Makefile')) && fs.existsSync(path.join(cur, 'web', 'package.json'))) {
      return { repoRoot: cur, webRoot: path.join(cur, 'web') };
    }
    cur = path.dirname(cur);
  }
  const fallbackRoot = path.resolve(__dirname, '..', '..');
  return { repoRoot: fallbackRoot, webRoot: path.join(fallbackRoot, 'web') };
}

const MIME_TYPES: Record<string, string> = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
};

class HttpError extends Error {
  readonly statusCode: number;
  constructor(statusCode: number, message: string) {
    super(message);
    this.name = 'HttpError';
    this.statusCode = statusCode;
  }
}

function sendJson(res: ServerResponse, status: number, payload: unknown): void {
  const body = JSON.stringify(payload);
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Cache-Control': 'no-store',
  });
  res.end(body);
}

// Stream and parse JSON bodies capped at 64 KiB; empty body defaults to {}.
async function readJsonBody<T = Record<string, unknown>>(req: IncomingMessage): Promise<T> {
  const chunks: Buffer[] = [];
  let total = 0;
  for await (const chunk of req) {
    const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    total += buf.length;
    if (total > 64 * 1024) {
      throw new HttpError(413, 'Request payload too large');
    }
    chunks.push(buf);
  }
  if (chunks.length === 0) return {} as T;
  let parsed: unknown;
  try {
    parsed = JSON.parse(Buffer.concat(chunks).toString('utf8'));
  } catch {
    throw new HttpError(400, 'Invalid JSON request body');
  }
  if (typeof parsed !== 'object' || parsed === null || Array.isArray(parsed)) {
    throw new HttpError(400, 'JSON request body must be an object');
  }
  return parsed as T;
}

// Serve static files with HEAD, Accept-Ranges, and RFC 9110 single-range 206/416.
function serveStaticFile(req: IncomingMessage, res: ServerResponse, filePath: string): boolean {
  if (!fs.existsSync(filePath)) return false;
  const st = fs.statSync(filePath);
  if (!st.isFile()) return false;

  const ext = path.extname(filePath).toLowerCase();
  const mime = MIME_TYPES[ext] ?? 'application/octet-stream';
  const size = st.size;
  const isHead = req.method === 'HEAD';
  const rangeHeader = req.headers.range;

  if (rangeHeader && /^bytes=/i.test(rangeHeader)) {
    const m = /^bytes=(\d*)-(\d*)$/i.exec(rangeHeader.trim());
    // Reject malformed or empty `bytes=-` headers with RFC 9110 416.
    if (!m || (m[1] === '' && m[2] === '')) {
      res.writeHead(416, { 'Content-Range': `bytes */${size}` });
      res.end();
      return true;
    }
    let start: number;
    let end: number;
    // Clamp suffix ranges at byte 0 and open-ended ranges at EOF (`size - 1`).
    if (m[1] === '') {
      const suffix = Number(m[2]);
      start = Math.max(0, size - suffix);
      end = size - 1;
    } else {
      start = Number(m[1]);
      end = m[2] === '' ? size - 1 : Math.min(size - 1, Number(m[2]));
    }
    if (
      !Number.isFinite(start) ||
      !Number.isFinite(end) ||
      start < 0 ||
      start >= size ||
      start > end
    ) {
      res.writeHead(416, { 'Content-Range': `bytes */${size}` });
      res.end();
      return true;
    }

    res.writeHead(206, {
      'Content-Type': mime,
      'Content-Length': String(end - start + 1),
      'Content-Range': `bytes ${start}-${end}/${size}`,
      'Accept-Ranges': 'bytes',
    });
    if (isHead) {
      res.end();
      return true;
    }
    const stream = fs.createReadStream(filePath, { start, end });
    // End cleanly if a disk read error occurs after 200/206 headers are flushed.
    stream.on('error', () => {
      if (!res.headersSent) res.writeHead(500);
      res.end();
    });
    stream.pipe(res);
    return true;
  }

  res.writeHead(200, {
    'Content-Type': mime,
    'Content-Length': String(size),
    'Accept-Ranges': 'bytes',
    'Cache-Control': ext === '.html' ? 'no-cache' : 'public, max-age=3600',
  });
  if (isHead) {
    res.end();
    return true;
  }
  const stream = fs.createReadStream(filePath);
  stream.on('error', () => {
    if (!res.headersSent) res.writeHead(500);
    res.end();
  });
  stream.pipe(res);
  return true;
}

export function createConsoleServer(opts?: {
  repoRoot?: string;
  webRoot?: string;
  initialArch?: Arch;
  initialCpus?: number;
  autoBoot?: boolean;
}) {
  const resolved = resolvePaths();
  const repoRoot = opts?.repoRoot ?? resolved.repoRoot;
  const webRoot = opts?.webRoot ?? resolved.webRoot;
  const distDir = path.join(webRoot, 'dist');

  const session = new QemuSession(repoRoot);
  const fsBridge = new FsBridge(session);
  const clients = new Set<WebSocket>();
  const getKernelMetrics = () => readKernelMetrics(repoRoot);

  const broadcast = (msg: ServerWsMessage) => {
    const raw = JSON.stringify(msg);
    for (const ws of clients) {
      if (ws.readyState === WebSocket.OPEN) {
        ws.send(raw);
      }
    }
  };

  const broadcastMetrics = () => {
    const metrics = getKernelMetrics();
    broadcast({ type: 'metrics', metrics });
    return metrics;
  };

  session.on('snapshot', (snapshot) => broadcast({ type: 'snapshot', snapshot }));
  session.on('terminal', (data: string) => broadcast({ type: 'terminal', data }));
  session.on('terminal_reset', (info: { arch: Arch; reason: string }) =>
    broadcast({ type: 'terminal_reset', arch: info.arch, reason: info.reason })
  );
  session.on('pulse', (pulse) => broadcast({ type: 'pulse', pulse }));
  session.on('recovery_step', (step) => broadcast({ type: 'recovery_step', ...step }));
  session.on('service_event', (ev) => broadcast({ type: 'service_event', ...ev }));
  session.on('avalanche_event', (ev) => broadcast({ type: 'avalanche_event', ...ev }));

  // ---- Guest Workflow Orchestrators ----

  async function runBenchVolume(volume: VolumeId): Promise<BenchResult> {
    const snap = session.getSnapshot();
    const volSvc = volume === 'xv6' ? 'xv6fsd' : volume === 'ext2' ? 'ext2d' : 'fat32d';
    const required = Array.from(
      new Set<ServiceId>(['vfsd', 'virtio_diskd', 'xv6fsd', 'consoled', 'uartd', volSvc])
    );
    const fused = required.filter((s) => snap.services[s].status === 'fused');
    if (fused.length > 0) {
      throw new Error(`${fused.join(', ')} 处于熔断关闭态，请先点击 RESET 恢复后再运行 vfsbench`);
    }
    if (volume !== 'xv6') {
      const m = await fsBridge.mountVolume(volume);
      if (!m.mounted) {
        throw new Error(`挂载 ${volume} 失败，已中止 vfsbench：${m.raw.trim() || 'mount failed'}`);
      }
    }
    const cfg =
      volume === 'xv6'
        ? { path: '/bench.tmp', iters: 3, sizeKb: 128 }
        : volume === 'ext2'
          ? { path: '/mnt/b.tmp', iters: 3, sizeKb: 256 }
          : { path: '/fat/b.tmp', iters: 3, sizeKb: 256 };

    const cmd = `vfsbench ${cfg.path} ${cfg.iters} ${cfg.sizeKb}`;
    const res = await session.execCommand(cmd, {
      label: `实机运行 ${cmd}`,
      timeoutMs: 45000,
    });
    const parsed = parseVfsBenchOutput(res.body);
    if (!parsed) {
      throw new Error(`vfsbench 输出解析失败: ${res.body.trim().slice(0, 120)}`);
    }
    return {
      volume,
      path: cfg.path,
      iters: parsed.iters,
      sizeKb: Math.round(parsed.bytes / 1024),
      writeTicks: parsed.writeTicks,
      readTicks: parsed.readTicks,
      wallMs: res.wallMs,
      arch: session.getArch(),
      raw: res.body,
      at: Date.now(),
    };
  }

  async function runInvariant(testId: InvariantTestId): Promise<InvariantResult> {
    const spec = INVARIANT_TESTS.find((t) => t.id === testId);
    if (!spec) {
      throw new Error(`Unknown invariant test: ${testId}`);
    }
    const snap = session.getSnapshot();
    const required: ServiceId[] =
      testId === 'svcrecovertest'
        ? [
            'procd',
            'timerd',
            'uartd',
            'consoled',
            'virtio_diskd',
            'xv6fsd',
            'ext2d',
            'fat32d',
            'vfsd',
          ]
        : testId === 'fscktest'
          ? ['procd', 'ext2d', 'fat32d', 'xv6fsd', 'virtio_diskd', 'vfsd', 'consoled', 'uartd']
          : testId === 'ipctest'
            ? ['procd', 'timerd', 'xv6fsd', 'virtio_diskd', 'vfsd', 'consoled', 'uartd']
            : ['procd', 'xv6fsd', 'virtio_diskd', 'vfsd', 'consoled', 'uartd'];
    const fusedList = required.filter((s) => snap.services[s].status === 'fused');
    if (fusedList.length > 0) {
      throw new Error(
        `${fusedList.join(', ')} 处于熔断关闭态，请先点击右下角 RESET 恢复后再运行 ${spec.title}`
      );
    }
    if (testId === 'svcrecovertest' || testId === 'fscktest') {
      // fscktest starts with clean offline fsck on dev 2 & 3, which is rejected
      // if /mnt or /fat is currently mounted (e.g. after mountAll / Guided Tour / vfsbench).
      if (testId === 'fscktest') {
        if (snap.volumes.ext2.mounted) {
          await fsBridge.umountVolume('ext2');
        }
        if (snap.volumes.fat32.mounted) {
          await fsBridge.umountVolume('fat32');
        }
      }
      await session.waitCrashWindowCooldown(required);
    }

    const timeoutMs = testId === 'svcrecovertest' ? 120000 : 45000;
    const res = await session.execCommand(spec.cmd, {
      label: `运行 ${spec.title}`,
      timeoutMs,
      // Refresh live PIDs after fault tests and clear stale secondary mount flags.
      quietMs: 120,
      syncProcsAfter: true,
      resetNonRootMountsAfter: testId === 'svcrecovertest' || testId === 'fscktest',
    });
    const verdict = parseInvariantOutput(testId, res.body);
    return {
      id: testId,
      passed: verdict.passed,
      wallMs: res.wallMs,
      summary: verdict.summary,
      raw: res.body,
      at: Date.now(),
    };
  }

  // Captures per-line host timestamps so async/bench phases report wallMs alongside guest ticks.
  async function runIpcLab(target: IpcLabCaseId | 'all'): Promise<IpcLabCaseResult[]> {
    const snap = session.getSnapshot();
    const required: ServiceId[] = [
      'procd',
      'timerd',
      'xv6fsd',
      'virtio_diskd',
      'vfsd',
      'consoled',
      'uartd',
    ];
    const fusedList = required.filter((s) => snap.services[s].status === 'fused');
    if (fusedList.length > 0) {
      throw new Error(
        `${fusedList.join(', ')} 处于熔断关闭态，请先点击右下角 RESET 恢复后再运行 IPC 实机实验`
      );
    }

    const cmd = target === 'all' ? 'ipcdemo all' : `ipcdemo ${target}`;
    const timings = createIpcDemoLineTimings();
    const res = await session.execCommand(cmd, {
      label: `实机运行 ${cmd}`,
      timeoutMs: 35000,
      quietMs: 100,
      onLine: (line, nowMs) => recordIpcDemoTimingLine(timings, line, nowMs),
    });

    if (/exec ipcdemo failed/.test(res.body)) {
      throw new Error(
        `磁盘镜像中缺少 /ipcdemo，请运行 make -C src ARCH=${session.getArch()} fs.img 重新构建镜像`
      );
    }

    const parsed = parseIpcDemoOutput(res.body, session.getArch(), timings, res.wallMs);
    if (parsed.length === 0) {
      throw new Error(`ipcdemo 输出解析失败: ${res.body.trim().slice(0, 140)}`);
    }
    return parsed;
  }

  // ---- HTTP Router & WebSocket Bridge ----

  const server = http.createServer(async (req, res) => {
    try {
      const url = new URL(req.url ?? '/', 'http://127.0.0.1');
      const pathname = url.pathname;
      const method = req.method ?? 'GET';

      if (pathname.startsWith('/api/')) {
        if (method === 'GET' && pathname === '/api/state') {
          return sendJson(res, 200, {
            snapshot: session.getSnapshot(),
            archProfiles: ARCH_PROFILES,
            benchmarks: BENCHMARK_BASELINES,
            kernelMetrics: getKernelMetrics(),
          });
        }

        if (method === 'GET' && pathname === '/api/metrics') {
          return sendJson(res, 200, {
            kernelMetrics: getKernelMetrics(),
          });
        }

        if (method === 'POST' && pathname === '/api/session/arch') {
          const body = await readJsonBody<{ arch?: Arch; cpus?: number }>(req);
          if (body.arch !== 'riscv' && body.arch !== 'loongarch') {
            return sendJson(res, 400, { error: 'arch must be riscv or loongarch' });
          }
          if (
            body.cpus !== undefined &&
            (!Number.isInteger(body.cpus) || body.cpus < MIN_CPU_COUNT || body.cpus > MAX_CPU_COUNT)
          ) {
            return sendJson(res, 400, {
              error: `cpus must be an integer between ${MIN_CPU_COUNT} and ${MAX_CPU_COUNT}`,
            });
          }
          const snapshot = await session.start(body.arch, 'switch_arch', body.cpus);
          const kernelMetrics = broadcastMetrics();
          return sendJson(res, 200, { snapshot, kernelMetrics });
        }

        if (method === 'POST' && pathname === '/api/session/cpus') {
          const body = await readJsonBody<{ cpus?: number }>(req);
          if (
            typeof body.cpus !== 'number' ||
            !Number.isInteger(body.cpus) ||
            body.cpus < MIN_CPU_COUNT ||
            body.cpus > MAX_CPU_COUNT
          ) {
            return sendJson(res, 400, {
              error: `cpus must be an integer between ${MIN_CPU_COUNT} and ${MAX_CPU_COUNT}`,
            });
          }
          const snapshot = await session.start(session.getArch(), 'switch_cpus', body.cpus);
          const kernelMetrics = broadcastMetrics();
          return sendJson(res, 200, { snapshot, kernelMetrics });
        }

        if (method === 'POST' && pathname === '/api/session/reset') {
          const snapshot = await session.start(session.getArch(), 'reset', session.getCpus());
          const kernelMetrics = broadcastMetrics();
          return sendJson(res, 200, { snapshot, kernelMetrics });
        }

        // Interactive `sh` is handled separately: it is a respawned user process, not a ServiceId.
        if (method === 'POST' && pathname === '/api/service/kill') {
          const body = await readJsonBody<{ service?: string }>(req);
          if (body.service === 'sh') {
            const result = await session.killShell();
            return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
          }
          if (!body.service || !isServiceId(body.service)) {
            return sendJson(res, 400, { error: 'Invalid service name' });
          }
          const result = await session.killService(body.service as ServiceId);
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/service/crash-loop') {
          const body = await readJsonBody<{ service?: string }>(req);
          if (!body.service || !isServiceId(body.service)) {
            return sendJson(res, 400, { error: 'Invalid service name' });
          }
          const result = await session.crashLoopService(body.service as ServiceId);
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/service/avalanche') {
          const result = await session.avalancheKillAll();
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/exec') {
          const body = await readJsonBody<{ command?: string; timeoutMs?: number }>(req);
          if (!body.command || typeof body.command !== 'string') {
            return sendJson(res, 400, { error: 'Missing command' });
          }
          // Cap commands at 480 bytes to fit consoled's 512-byte canonical input line buffer.
          if (Buffer.byteLength(body.command, 'utf8') > 480) {
            return sendJson(res, 400, { error: 'Command exceeds 480-byte UART line limit' });
          }
          let timeoutMs: number | undefined;
          if (body.timeoutMs !== undefined) {
            if (
              typeof body.timeoutMs !== 'number' ||
              !Number.isFinite(body.timeoutMs) ||
              body.timeoutMs < 1000 ||
              body.timeoutMs > 180000
            ) {
              return sendJson(res, 400, {
                error: 'timeoutMs must be a finite number between 1000 and 180000',
              });
            }
            timeoutMs = Math.floor(body.timeoutMs);
          }
          const trimmedCmd = body.command.trim();
          let syncProcsAfter = false;
          let resetNonRootMountsAfter = false;
          if (trimmedCmd === 'vfsrecovertest') {
            // vfsrecovertest mounts ext2/fat32 on its own /vrec_* paths (EBUSY if /mnt or /fat
            // are already mounted) and kills vfsd 4 times in rapid succession (must wait out any
            // prior 5s crash window so init never trips the 5-crash/5s circuit breaker).
            const snap = session.getSnapshot();
            if (snap.volumes.ext2.mounted) {
              await fsBridge.umountVolume('ext2');
            }
            if (snap.volumes.fat32.mounted) {
              await fsBridge.umountVolume('fat32');
            }
            await session.waitCrashWindowCooldown(['vfsd']);
            syncProcsAfter = true;
            resetNonRootMountsAfter = true;
          }
          const result = await session.execCommand(body.command, {
            timeoutMs,
            syncProcsAfter,
            resetNonRootMountsAfter,
          });
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/fs/mount') {
          const body = await readJsonBody<{ volume?: VolumeId }>(req);
          if (body.volume !== 'xv6' && body.volume !== 'ext2' && body.volume !== 'fat32') {
            return sendJson(res, 400, { error: 'Invalid volume' });
          }
          const result = await fsBridge.mountVolume(body.volume);
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/fs/umount') {
          const body = await readJsonBody<{ volume?: VolumeId }>(req);
          if (body.volume !== 'ext2' && body.volume !== 'fat32') {
            return sendJson(res, 400, { error: 'Only ext2 or fat32 can be unmounted' });
          }
          const result = await fsBridge.umountVolume(body.volume);
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/fs/mount-all') {
          const result = await fsBridge.mountAll();
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'GET' && pathname === '/api/fs/ls') {
          const dirPath = url.searchParams.get('path') ?? '/';
          const entries = await fsBridge.listDir(dirPath);
          return sendJson(res, 200, { path: dirPath, entries, snapshot: session.getSnapshot() });
        }

        if (method === 'GET' && pathname === '/api/fs/read') {
          const filePath = url.searchParams.get('path') ?? '';
          const result = await fsBridge.readFile(filePath);
          return sendJson(res, 200, result);
        }

        if (method === 'POST' && pathname === '/api/fs/write') {
          const body = await readJsonBody<{ path?: string; content?: string }>(req);
          const result = await fsBridge.writeFile(body.path ?? '', body.content ?? '');
          return sendJson(res, 200, result);
        }

        if (method === 'POST' && pathname === '/api/fs/mkdir') {
          const body = await readJsonBody<{ path?: string }>(req);
          const result = await fsBridge.makeDir(body.path ?? '');
          return sendJson(res, 200, result);
        }

        if (method === 'POST' && pathname === '/api/fs/rm') {
          const body = await readJsonBody<{ path?: string }>(req);
          const result = await fsBridge.removePath(body.path ?? '');
          return sendJson(res, 200, result);
        }

        if (method === 'POST' && pathname === '/api/fs/copy') {
          const body = await readJsonBody<{ src?: string; dst?: string }>(req);
          const result = await fsBridge.copyFile(body.src ?? '', body.dst ?? '');
          return sendJson(res, 200, result);
        }

        if (method === 'POST' && pathname === '/api/fs/fsck') {
          const body = await readJsonBody<{ volume?: 'ext2' | 'fat32'; cycle?: boolean }>(req);
          if (body.volume !== 'ext2' && body.volume !== 'fat32') {
            return sendJson(res, 400, { error: 'fsck supports ext2 or fat32' });
          }
          if (body.cycle) {
            const result = await fsBridge.runFsckCycle(body.volume);
            return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
          }
          const result = await fsBridge.runFsck(body.volume);
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/bench/run') {
          const body = await readJsonBody<{ volume?: VolumeId | 'all' }>(req);
          const target = body.volume ?? 'ext2';
          // Run volumes sequentially over the single-flight QEMU UART queue.
          if (target === 'all') {
            const results: BenchResult[] = [];
            for (const v of ['xv6', 'ext2', 'fat32'] as VolumeId[]) {
              results.push(await runBenchVolume(v));
            }
            return sendJson(res, 200, { results, snapshot: session.getSnapshot() });
          }
          if (target !== 'xv6' && target !== 'ext2' && target !== 'fat32') {
            return sendJson(res, 400, { error: 'Invalid benchmark volume' });
          }
          const result = await runBenchVolume(target);
          return sendJson(res, 200, { results: [result], snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/verify/run') {
          const body = await readJsonBody<{ test?: InvariantTestId }>(req);
          if (
            body.test !== 'ipctest' &&
            body.test !== 'svcrecovertest' &&
            body.test !== 'fscktest' &&
            body.test !== 'dvmmap_pmem'
          ) {
            return sendJson(res, 400, { error: 'Invalid invariant test id' });
          }
          const result = await runInvariant(body.test);
          return sendJson(res, 200, { result, snapshot: session.getSnapshot() });
        }

        if (method === 'POST' && pathname === '/api/ipc-lab/run') {
          const body = await readJsonBody<{ target?: string }>(req);
          const target = body.target ?? 'all';
          if (target !== 'all' && !isIpcLabCaseId(target)) {
            return sendJson(res, 400, {
              error: 'target must be one of all, badge, topo, grant, async, bench',
            });
          }
          const results = await runIpcLab(target);
          return sendJson(res, 200, { results, snapshot: session.getSnapshot() });
        }

        if (method === 'GET' && pathname === '/api/source') {
          const relPath = url.searchParams.get('path') ?? '';
          const parseOpt = (k: string): number | undefined => {
            const v = url.searchParams.get(k);
            if (v === null || v === '') return undefined;
            if (!/^\d+$/.test(v)) {
              throw new HttpError(400, `Query parameter '${k}' must be a positive integer`);
            }
            const n = Number(v);
            if (!Number.isSafeInteger(n) || n < 1) {
              throw new HttpError(400, `Query parameter '${k}' must be a positive integer`);
            }
            return n;
          };
          const result = readRepoSource(repoRoot, relPath, {
            startLine: parseOpt('start'),
            endLine: parseOpt('end'),
            highlightStart: parseOpt('highlightStart'),
            highlightEnd: parseOpt('highlightEnd'),
            anchor: url.searchParams.get('anchor') ?? undefined,
            span: parseOpt('span'),
          });
          return sendJson(res, 200, result);
        }

        return sendJson(res, 404, { error: `Unknown API route: ${pathname}` });
      }

      // Serve built static assets from web/dist/
      const cleanRel = pathname === '/' ? 'index.html' : pathname.replace(/^\/+/, '');
      const safeRel = path.posix.normalize(cleanRel);
      if (!safeRel.startsWith('..')) {
        const distFile = path.join(distDir, safeRel);
        if (serveStaticFile(req, res, distFile)) return;
        // Fall back to index.html for extensionless SPA routes; 404 missing assets.
        const distIndex = path.join(distDir, 'index.html');
        if (!pathname.includes('.') && serveStaticFile(req, res, distIndex)) return;
      }

      res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
      res.end('Not found. Run `npm run build` in web/ or open Vite dev server on :5173.');
    } catch (err) {
      // Translate typed HTTP/sandbox errors to 4xx and unexpected failures to 500 JSON.
      if (err instanceof HttpError || err instanceof SourceAccessError) {
        return sendJson(res, err.statusCode, { error: err.message });
      }
      const msg = err instanceof Error ? err.message : String(err);
      return sendJson(res, 500, { error: msg });
    }
  });

  const wss = new WebSocketServer({ server, path: '/ws' });
  wss.on('connection', (ws) => {
    // Push snapshot, live metrics, and terminal scrollback immediately on reconnect.
    clients.add(ws);
    ws.send(JSON.stringify({ type: 'snapshot', snapshot: session.getSnapshot() } satisfies ServerWsMessage));
    ws.send(JSON.stringify({ type: 'metrics', metrics: getKernelMetrics() } satisfies ServerWsMessage));
    const hist = session.getTerminalHistory();
    if (hist) {
      ws.send(JSON.stringify({ type: 'terminal_history', data: hist } satisfies ServerWsMessage));
    }

    ws.on('message', (raw) => {
      try {
        const msg = JSON.parse(raw.toString('utf8')) as ClientWsMessage;
        if (msg.type === 'stdin' && typeof msg.data === 'string') {
          session.sendRawStdin(msg.data);
        } else if (msg.type === 'ctrl_p') {
          session.sendCtrlP();
        }
      } catch {
        // ignore malformed client frames
      }
    });

    ws.on('close', () => {
      clients.delete(ws);
    });
  });

  // Close listeners and tear down the child QEMU process group cleanly.
  const shutdown = async () => {
    wss.close();
    server.close();
    await session.stop();
  };

  const boot = async () => {
    if (opts?.autoBoot !== false) {
      const snap = await session.start(
        opts?.initialArch ?? 'loongarch',
        'initial_boot',
        opts?.initialCpus ?? DEFAULT_CPU_COUNT
      );
      broadcastMetrics();
      return snap;
    }
    return session.getSnapshot();
  };

  return { server, wss, session, fsBridge, boot, shutdown };
}

// Run standalone when executed directly
const isMain =
  process.argv[1] &&
  path.resolve(process.argv[1]) === path.resolve(__filename);

if (isMain) {
  const port = Number(process.env.PORT ?? 4173);
  const host = process.env.HOST ?? '127.0.0.1';
  const initialArch: Arch =
    process.env.ARCH === 'riscv' ? 'riscv' : 'loongarch';
  const envCpus = Number(process.env.CPUS ?? DEFAULT_CPU_COUNT);
  const initialCpus =
    Number.isInteger(envCpus) && envCpus >= MIN_CPU_COUNT && envCpus <= MAX_CPU_COUNT
      ? envCpus
      : DEFAULT_CPU_COUNT;

  const app = createConsoleServer({ initialArch, initialCpus, autoBoot: true });

  const handleSignal = async (sig: string) => {
    console.log(`\n[web-console] received ${sig}, shutting down QEMU cleanly...`);
    await app.shutdown();
    process.exit(0);
  };

  process.on('SIGINT', () => void handleSignal('SIGINT'));
  process.on('SIGTERM', () => void handleSignal('SIGTERM'));

  const onListenError = (err: NodeJS.ErrnoException) => {
    if (err.code === 'EADDRINUSE') {
      console.error(
        `[web-console] ERROR: 端口 ${host}:${port} 已被占用（可能已有旧的 make web 正在运行）。\n` +
          `  -> 请先停止旧实例，或改用其他端口启动：PORT=${port + 1} make web`
      );
      process.exit(1);
    }
    console.error('[web-console] server error:', err);
    process.exit(1);
  };
  app.server.on('error', onListenError);
  app.wss.on('error', () => {
    // Server error listener above already reports bind failures cleanly.
  });

  // Bind HTTP before booting QEMU so clients can watch live boot output.
  app.server.listen(port, host, () => {
    console.log(`[web-console] server listening on http://${host}:${port}`);
    app.boot().then(
      (snap) => {
        console.log(
          `[web-console] ${snap.arch} QEMU ready in ${snap.bootMs}ms (sh pid=${snap.shPid})`
        );
      },
      (err) => {
        console.error('[web-console] initial QEMU boot failed:', err);
      }
    );
  });
}
