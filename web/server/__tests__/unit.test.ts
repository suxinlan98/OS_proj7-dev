// SPDX-License-Identifier: BSD-2-Clause
// Unit tests for telemetry-parser, source-reader security boundaries, and fs-bridge validation.

import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import {
  formatKib,
  formatSignedPct,
  IPC_LAB_CATALOG,
  IPC_LAB_ORDER,
  KERNEL_SOURCES,
  MONOLITHIC_BASELINE,
  NODE_CAPABILITY_CONTRACTS,
  SERVICE_CATALOG,
  SH_SOURCES,
  TOPO_SOURCE_LINK,
  type SourceLink,
} from '../../shared/catalog.js';
import type { KernelMetrics, SelectableNodeId } from '../../shared/protocol.js';
import { GUIDE_STEPS } from '../../src/scenarios/guide.js';
import { validateGuestPath, validateTextContent } from '../fs-bridge.js';
import { createConsoleServer } from '../index.js';
import {
  countTextLines,
  parseKernelElfBuffer,
  readKernelMetrics,
  readKernelSourceMetrics,
} from '../kernel-metrics.js';
import { extractCommandBody } from '../qemu-session.js';
import { readRepoSource, SourceAccessError } from '../source-reader.js';
import {
  createIpcDemoLineTimings,
  inferCommandPulses,
  parseInvariantOutput,
  parseIpcDemoOutput,
  parseLsOutput,
  parseTelemetryLine,
  parseVfsBenchOutput,
  recordIpcDemoTimingLine,
  TelemetryStreamParser,
} from '../telemetry-parser.js';

const REPO_ROOT = path.resolve(import.meta.dirname, '..', '..', '..');

// ---- Telemetry, Output & Relay Inference ----

describe('telemetry-parser', () => {
  it('parses init restart, crash loop, sh start, and procdump lines', () => {
    expect(parseTelemetryLine('$ init: restarted ext2d (pid 18)')).toEqual({
      kind: 'service_restarted',
      service: 'ext2d',
      pid: 18,
      raw: 'init: restarted ext2d (pid 18)',
    });

    expect(
      parseTelemetryLine('init: ext2d crash loop detected, endpoint closed')
    ).toEqual({
      kind: 'service_fused',
      service: 'ext2d',
      reason: 'crash_loop',
      raw: 'init: ext2d crash loop detected, endpoint closed',
    });

    expect(parseTelemetryLine('init: starting sh')).toEqual({
      kind: 'sh_started',
      raw: 'init: starting sh',
    });

    expect(parseTelemetryLine('5     1     svc   130   live    virtio_diskd')).toEqual({
      kind: 'procdump_row',
      pid: 5,
      procState: 'live',
      name: 'virtio_diskd',
    });

    // Inline restart notices printed without preceding newline (e.g. svcrecovertest)
    expect(
      parseTelemetryLine(
        '[2/9] testing fat32d auto-recovery & stale FD invalidation... init: restarted fat32d (pid 12)'
      )
    ).toEqual({
      kind: 'service_restarted',
      service: 'fat32d',
      pid: 12,
      raw: 'init: restarted fat32d (pid 12)',
    });

    expect(
      parseTelemetryLine(
        '[7/9] testing... init: ext2d crash loop detected, endpoint closed'
      )
    ).toEqual({
      kind: 'service_fused',
      service: 'ext2d',
      reason: 'crash_loop',
      raw: 'init: ext2d crash loop detected, endpoint closed',
    });
  });

  it('handles split chunks seamlessly in TelemetryStreamParser', () => {
    const parser = new TelemetryStreamParser();
    expect(parser.feed('init: restarted vir')).toEqual([]);
    expect(parser.feed('tio_diskd (pid 21)\nmount: ext2 on /mnt dev 2\n')).toEqual([
      {
        kind: 'service_restarted',
        service: 'virtio_diskd',
        pid: 21,
        raw: 'init: restarted virtio_diskd (pid 21)',
      },
      {
        kind: 'mount',
        fstype: 'ext2',
        mountPoint: '/mnt',
        dev: 2,
        raw: 'mount: ext2 on /mnt dev 2',
      },
    ]);
  });

  it('parses ls output including LFN / >14-char names', () => {
    const sample = [
      '.              1 2 1024',
      '..             1 1 1024',
      'lost+found     1 11 12288',
      'hello.c        2 12 95',
      'verylongfilename.txt 2 13 95',
      'console        3 20 0',
    ].join('\n');

    const entries = parseLsOutput(sample, '/mnt');
    expect(entries).toEqual([
      { name: 'lost+found', path: '/mnt/lost+found', type: 'dir', ino: 11, size: 12288 },
      { name: 'console', path: '/mnt/console', type: 'device', ino: 20, size: 0 },
      { name: 'hello.c', path: '/mnt/hello.c', type: 'file', ino: 12, size: 95 },
      {
        name: 'verylongfilename.txt',
        path: '/mnt/verylongfilename.txt',
        type: 'file',
        ino: 13,
        size: 95,
      },
    ]);
  });

  it('parses vfsbench and invariant test results', () => {
    const bench = parseVfsBenchOutput(
      'vfsbench: write 3 x 262144 bytes = 8 ticks\nvfsbench: read 3 x 262144 bytes = 3 ticks\n'
    );
    expect(bench).toEqual({ iters: 3, bytes: 262144, writeTicks: 8, readTicks: 3 });

    expect(parseInvariantOutput('ipctest', '=== ALL IPC TESTS PASSED! ===\n').passed).toBe(true);
    expect(
      parseInvariantOutput('fscktest', 'fscktest: ALL_OK [TOKEN:FSCK_SELF_HEAL_OK_42]\n').passed
    ).toBe(true);
    expect(
      parseInvariantOutput('dvmmap_pmem', 'dvmmaptest: ALL_OK\npmemtest: ALL_OK\n').passed
    ).toBe(true);
    expect(parseInvariantOutput('dvmmap_pmem', 'dvmmaptest: ALL_OK\n').passed).toBe(false);
  });

  it('extracts clean command body and preserves exact bytes when requested', () => {
    expect(extractCommandBody('cat /mnt/demo.txt\nhello world\n$ ', 'cat /mnt/demo.txt')).toBe(
      'hello world'
    );
    expect(
      extractCommandBody('cat /mnt/demo.txt\nhello world\n$ ', 'cat /mnt/demo.txt', {
        preserveTrailingNewline: true,
      })
    ).toBe('hello world\n');
    expect(
      extractCommandBody('cat /mnt/demo.txt\nno-newline$ ', 'cat /mnt/demo.txt', {
        preserveTrailingNewline: true,
      })
    ).toBe('no-newline');
    expect(
      extractCommandBody('cat /mnt/empty.txt\n$ ', 'cat /mnt/empty.txt', {
        preserveTrailingNewline: true,
      })
    ).toBe('');
    expect(
      extractCommandBody('cat /mnt/dollar.txt\nprompt=$ $ ', 'cat /mnt/dollar.txt', {
        preserveTrailingNewline: true,
      })
    ).toBe('prompt=$ ');
    expect(inferCommandPulses('cat /mnt/a > /fat/b').length).toBe(2);

    // Verify staged hop-by-hop architectural relay paths (downward request + upward reply/CAP_N)
    const ext2Pulses = inferCommandPulses('ls /mnt');
    expect(ext2Pulses.length).toBe(1);
    expect(ext2Pulses[0].hops.length).toBe(8);
    expect(ext2Pulses[0].hops[0]).toMatchObject({
      edge: 'sh-vfsd',
      direction: 'down',
      fromNode: 'sh',
      toNode: 'vfsd',
    });
    expect(ext2Pulses[0].hops[2].isolation).toContain('EXT2');
    expect(ext2Pulses[0].hops[7]).toMatchObject({
      edge: 'sh-vfsd',
      direction: 'up',
      reversePath: true,
      fromNode: 'vfsd',
      toNode: 'sh',
    });

    const consolePulses = inferCommandPulses('echo hello');
    expect(consolePulses[0].hops.length).toBe(8);
    expect(consolePulses[0].hops[4]).toMatchObject({
      edge: 'uartd-kernel',
      direction: 'up',
      reversePath: true,
      kind: 'notify',
      fromNode: 'kernel',
      toNode: 'uartd',
    });
    expect(consolePulses[0].hops[5]).toMatchObject({
      edge: 'uartd-consoled',
      direction: 'up',
      reversePath: false,
      kind: 'notify',
    });
    expect(consolePulses[0].hops[6]).toMatchObject({
      edge: 'vfsd-consoled',
      direction: 'up',
      reversePath: true,
      kind: 'sync',
      fromNode: 'consoled',
      toNode: 'vfsd',
    });

    // Verify ps (srvd + procd), ps -s (srvd only), forktest (procd -> vfsd), and timerd relays
    const psPulses = inferCommandPulses('ps');
    expect(psPulses[0].hops.length).toBe(4);
    expect(psPulses[0].hops[0]).toMatchObject({
      edge: 'sh-init',
      fromNode: 'sh',
      toNode: 'init',
    });
    expect(psPulses[0].hops[2]).toMatchObject({
      edge: 'sh-procd',
      fromNode: 'sh',
      toNode: 'procd',
    });

    const psSvcPulses = inferCommandPulses('ps -s');
    expect(psSvcPulses[0].hops.length).toBe(2);
    expect(psSvcPulses[0].hops[0]).toMatchObject({
      edge: 'sh-init',
      fromNode: 'sh',
      toNode: 'init',
    });

    const forkPulses = inferCommandPulses('forktest');
    expect(forkPulses[0].hops[0]).toMatchObject({
      edge: 'sh-procd',
      fromNode: 'sh',
      toNode: 'procd',
    });
    expect(forkPulses[0].hops[1]).toMatchObject({
      edge: 'procd-vfsd',
      fromNode: 'procd',
      toNode: 'vfsd',
    });

    const timerPulses = inferCommandPulses('sleep 1');
    expect(timerPulses[0].hops[0]).toMatchObject({
      edge: 'sh-timerd',
      fromNode: 'sh',
      toNode: 'timerd',
    });
    expect(timerPulses[0].hops[1]).toMatchObject({
      edge: 'timerd-kernel',
      fromNode: 'timerd',
      toNode: 'kernel',
    });

    // Verify hop-to-hop topological continuity (every hop[i].toNode === hop[i+1].fromNode)
    for (const cmd of [
      'ls /mnt',
      'cat /fat/a.txt',
      'ls /',
      'echo hello',
      'ps',
      'ps -s',
      'forktest',
      'sleep 1',
    ]) {
      const hops = inferCommandPulses(cmd)[0].hops;
      for (let i = 0; i + 1 < hops.length; i++) {
        expect(hops[i].toNode, `${cmd} hop ${i}->${i + 1}`).toBe(hops[i + 1].fromNode);
      }
    }
  });

  it('parses ipcdemo structured output and streaming phase wall-clock timings', () => {
    const sample = [
      '[ipcdemo] BEGIN case=topo',
      '[ipcdemo] ACTOR case=topo role=client pid=10 tier=0',
      '[ipcdemo] ACTOR case=topo role=mid pid=15 tier=20',
      '[ipcdemo] ACTOR case=topo role=leaf pid=14 tier=30',
      '[ipcdemo] CHECK case=topo id=down_call op=ipc_call(Mid:20->Leaf:30) rc=0 expect=0 ok=1 detail=EIPC_OK',
      '[ipcdemo] CHECK case=topo id=up_call_topo op=ipc_call(Leaf:30->Mid:20) rc=-7 expect=-7 ok=1 detail=EIPC_TOPO',
      '[ipcdemo] END case=topo ok=1 ticks=0',
      '[ipcdemo] BEGIN case=async',
      '[ipcdemo] ACTOR case=async role=client pid=10 tier=0',
      '[ipcdemo] ACTOR case=async role=worker pid=17 tier=0',
      '[ipcdemo] PHASE case=async name=sync_start',
      '[ipcdemo] PHASE case=async name=sync_end ticks=6 count=6',
      '[ipcdemo] PHASE case=async name=async_start',
      '[ipcdemo] PHASE case=async name=async_end ticks=1 count=6 peak=6 order=5,4,3,2,1,0',
      '[ipcdemo] CHECK case=async id=sync_serial op=ipc_call(x6,1t) rc=0 expect=0 ok=1 detail=ticks=6',
      '[ipcdemo] CHECK case=async id=async_pipeline op=ipc_acall+areap(x6) rc=0 expect=0 ok=1 detail=ticks=1,peak=6',
      '[ipcdemo] END case=async ok=1 ticks=7',
    ];
    const timings = createIpcDemoLineTimings();
    const fakeStamps = [
      100, 102, 103, 104, 105, 106, 118,
      120, 121, 122, 125, 735, 740, 855, 856, 857, 860,
    ];
    sample.forEach((line, i) => recordIpcDemoTimingLine(timings, line, fakeStamps[i]));

    const parsed = parseIpcDemoOutput(sample.join('\n'), 'loongarch', timings, 760);
    expect(parsed.length).toBe(2);
    expect(parsed[0]).toMatchObject({
      id: 'topo',
      arch: 'loongarch',
      passed: true,
      wallMs: 18,
    });
    expect(parsed[0].actors).toHaveLength(3);
    expect(parsed[0].checks[1].rc).toBe(-7);

    expect(parsed[1]).toMatchObject({
      id: 'async',
      passed: true,
      ticks: 7,
      wallMs: 740,
    });
    expect(parsed[1].metrics).toEqual([
      {
        key: 'sync_serial',
        label: '同步串行 ipc_call',
        ticks: 6,
        wallMs: 610,
        count: 6,
      },
      {
        key: 'async_pipeline',
        label: '并发管线 ipc_acall/areap',
        ticks: 1,
        wallMs: 115,
        count: 6,
        extra: { peak: '6', order: '5,4,3,2,1,0' },
      },
    ]);
  });
});

// ---- Guest Path & Content Validation ----

describe('fs-bridge path and content validation', () => {
  it('accepts safe guest paths and rejects traversal / shell metacharacters', () => {
    expect(validateGuestPath('/mnt/demo.txt')).toBe('/mnt/demo.txt');
    expect(validateGuestPath('/fat//sub_1/LongName-2.txt/')).toBe('/fat/sub_1/LongName-2.txt');
    expect(validateGuestPath('/')).toBe('/');

    expect(() => validateGuestPath('/mnt/../etc')).toThrow();
    expect(() => validateGuestPath('/mnt/a; rm /sh')).toThrow();
    expect(() => validateGuestPath('/mnt/space name.txt')).toThrow();
    expect(() => validateGuestPath('/mnt/"quoted"')).toThrow();
    expect(() => validateGuestPath('relative/path')).toThrow();
  });

  it('validates text content byte cap and rejects line-discipline / QEMU control bytes', () => {
    expect(validateTextContent('hello\n\t你好世界\r\n')).toBeGreaterThan(0);
    expect(validateTextContent('')).toBe(0);
    expect(() => validateTextContent('a'.repeat(8193))).toThrow();
    expect(() => validateTextContent('hi\x01x')).toThrow();
    expect(() => validateTextContent('hi\x04echo pwn')).toThrow();
    expect(() => validateTextContent('hi\x10')).toThrow();
    expect(() => validateTextContent('hi\x15')).toThrow();
    expect(() => validateTextContent('hi\x00')).toThrow();
    expect(() => validateTextContent('hi\x7f')).toThrow();
  });
});

// ---- Source Reader Sandbox & Catalog Anchors ----

describe('source-reader security whitelist', () => {
  it('resolves dynamic symbol anchors and verifies every catalog SourceLink against live src/', () => {
    const allNodeIds: SelectableNodeId[] = [
      'init',
      'procd',
      'timerd',
      'vfsd',
      'xv6fsd',
      'ext2d',
      'fat32d',
      'consoled',
      'virtio_diskd',
      'uartd',
      'sh',
      'kernel',
    ];
    for (const id of allNodeIds) {
      expect(NODE_CAPABILITY_CONTRACTS[id]).toBeDefined();
      expect(NODE_CAPABILITY_CONTRACTS[id].caps.length).toBeGreaterThan(0);
      expect(NODE_CAPABILITY_CONTRACTS[id].denials.length).toBeGreaterThan(0);
    }

    const allLinks: SourceLink[] = [
      TOPO_SOURCE_LINK,
      ...SH_SOURCES,
      ...KERNEL_SOURCES('riscv'),
      ...KERNEL_SOURCES('loongarch'),
      ...Object.values(SERVICE_CATALOG).flatMap((svc) => [
        ...svc.sources('riscv'),
        ...svc.sources('loongarch'),
      ]),
      ...allNodeIds.flatMap((id) => [
        NODE_CAPABILITY_CONTRACTS[id].initSource('riscv'),
        NODE_CAPABILITY_CONTRACTS[id].initSource('loongarch'),
      ]),
      ...IPC_LAB_ORDER.flatMap((id) => IPC_LAB_CATALOG[id].sources),
      ...GUIDE_STEPS.flatMap((step) => [
        ...step.sources('riscv'),
        ...step.sources('loongarch'),
      ]),
    ];

    // Verify guided tour steps have contiguous indices and unique IDs
    expect(GUIDE_STEPS.map((s) => s.index)).toEqual([1, 2, 3, 4, 5, 6, 7, 8]);
    expect(new Set(GUIDE_STEPS.map((s) => s.id)).size).toBe(GUIDE_STEPS.length);

    for (const link of allLinks) {
      const res = readRepoSource(REPO_ROOT, link.path, {
        highlightStart: link.highlightStart,
        highlightEnd: link.highlightEnd,
        anchor: link.anchor,
        span: link.spanLines,
      });
      expect(res.path).toBe(link.path);
      expect(res.lines.length).toBeGreaterThan(0);
      if (link.anchor) {
        const hlLine = res.lines.find((l) => l.line === res.highlightStart);
        expect(hlLine, `${link.label} (${link.path}) anchor "${link.anchor}"`).toBeDefined();
        expect(hlLine!.text).toContain(link.anchor);
      }
    }

    // Verify semantic anchor accuracy (prevent hitting unrelated earlier occurrences)
    const shInitRes = readRepoSource(REPO_ROOT, SH_SOURCES[1].path, {
      anchor: SH_SOURCES[1].anchor,
      span: SH_SOURCES[1].spanLines,
    });
    const shBlock = shInitRes.lines
      .filter((l) => l.line >= (shInitRes.highlightStart ?? 0) && l.line <= (shInitRes.highlightEnd ?? 0))
      .map((l) => l.text)
      .join('\n');
    expect(shBlock).toContain('proc_fork_cfg(FORK_CLEAN_CAPS');
    expect(shBlock).toContain('execve("/sh"');

    // Non-finite numeric options must gracefully fall back instead of returning NaN/empty
    const nanSafe = readRepoSource(REPO_ROOT, 'src/abi/vfs_abi.h', {
      startLine: Number.NaN,
      endLine: Number.NaN,
    });
    expect(nanSafe.startLine).toBe(1);
    expect(nanSafe.lines.length).toBeGreaterThan(0);
  });

  it('blocks path traversal and non-src files', () => {
    expect(() => readRepoSource(REPO_ROOT, '../etc/passwd')).toThrow(SourceAccessError);
    expect(() => readRepoSource(REPO_ROOT, 'src/../../Makefile')).toThrow(SourceAccessError);
    expect(() => readRepoSource(REPO_ROOT, 'docs/web-console.md')).toThrow(SourceAccessError);
    expect(() => readRepoSource(REPO_ROOT, '/etc/passwd')).toThrow(SourceAccessError);
    expect(() => readRepoSource(REPO_ROOT, 'src/kernel/ipc/ipc.c\0.txt')).toThrow(SourceAccessError);
  });
});

// ---- HTTP API Validation & Static Range Serving ----

// Raw node:http client for inspecting exact status codes, headers, and byte bodies.
function rawHttp(
  port: number,
  method: string,
  reqPath: string,
  body?: string,
  headers?: Record<string, string>
): Promise<{ status: number; headers: http.IncomingHttpHeaders; body: Buffer }> {
  return new Promise((resolve, reject) => {
    const req = http.request(
      { hostname: '127.0.0.1', port, method, path: reqPath, headers },
      (res) => {
        const chunks: Buffer[] = [];
        res.on('data', (c) => chunks.push(Buffer.isBuffer(c) ? c : Buffer.from(c)));
        res.on('end', () =>
          resolve({
            status: res.statusCode ?? 0,
            headers: res.headers,
            body: Buffer.concat(chunks),
          })
        );
      }
    );
    req.on('error', reject);
    if (body !== undefined) req.write(body);
    req.end();
  });
}

describe('HTTP API validation and static Range serving', () => {
  const tmpWebRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'xv6-web-static-'));
  const samplePayload = Buffer.from('HN-xv6-static-range-check-payload-'.repeat(64), 'utf8');
  fs.mkdirSync(path.join(tmpWebRoot, 'dist'), { recursive: true });
  fs.writeFileSync(path.join(tmpWebRoot, 'dist', 'sample.txt'), samplePayload);

  const app = createConsoleServer({ repoRoot: REPO_ROOT, webRoot: tmpWebRoot, autoBoot: false });
  let port = 0;

  beforeAll(async () => {
    await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
    const addr = app.server.address();
    if (!addr || typeof addr === 'string') throw new Error('Failed to bind test server');
    port = addr.port;
  });

  afterAll(async () => {
    await app.shutdown();
    fs.rmSync(tmpWebRoot, { recursive: true, force: true });
  });

  it('returns 400/413 for malformed, non-object, oversized, and out-of-range API requests', async () => {
    const badJson = await rawHttp(port, 'POST', '/api/session/arch', '{broken', {
      'Content-Type': 'application/json',
    });
    expect(badJson.status).toBe(400);

    const nullJson = await rawHttp(port, 'POST', '/api/session/arch', 'null', {
      'Content-Type': 'application/json',
    });
    expect(nullJson.status).toBe(400);

    const arrayJson = await rawHttp(port, 'POST', '/api/session/arch', '[]', {
      'Content-Type': 'application/json',
    });
    expect(arrayJson.status).toBe(400);

    const tooLarge = await rawHttp(
      port,
      'POST',
      '/api/fs/write',
      JSON.stringify({ path: '/mnt/x.txt', content: 'A'.repeat(70000) }),
      { 'Content-Type': 'application/json' }
    );
    expect(tooLarge.status).toBe(413);

    const badSourceParam = await rawHttp(
      port,
      'GET',
      '/api/source?path=src/abi/vfs_abi.h&start=abc'
    );
    expect(badSourceParam.status).toBe(400);

    const badTimeout = await rawHttp(
      port,
      'POST',
      '/api/exec',
      JSON.stringify({ command: 'echo ok', timeoutMs: -5 }),
      { 'Content-Type': 'application/json' }
    );
    expect(badTimeout.status).toBe(400);

    const longCmd = await rawHttp(
      port,
      'POST',
      '/api/exec',
      JSON.stringify({ command: 'echo ' + 'a'.repeat(500) }),
      { 'Content-Type': 'application/json' }
    );
    expect(longCmd.status).toBe(400);

    const badIpcLab = await rawHttp(
      port,
      'POST',
      '/api/ipc-lab/run',
      JSON.stringify({ target: 'nonexistent_case' }),
      { 'Content-Type': 'application/json' }
    );
    expect(badIpcLab.status).toBe(400);

    for (const badCpus of [0, 9, -1, 2.5, '4']) {
      const res = await rawHttp(
        port,
        'POST',
        '/api/session/cpus',
        JSON.stringify({ cpus: badCpus }),
        { 'Content-Type': 'application/json' }
      );
      expect(res.status, `bad cpus=${String(badCpus)}`).toBe(400);
    }

    const badArchCpus = await rawHttp(
      port,
      'POST',
      '/api/session/arch',
      JSON.stringify({ arch: 'riscv', cpus: 16 }),
      { 'Content-Type': 'application/json' }
    );
    expect(badArchCpus.status).toBe(400);
  });

  it('serves static assets with Content-Length, Accept-Ranges, HTTP 206 Range, and HEAD support', async () => {
    const full = await rawHttp(port, 'GET', '/sample.txt');
    expect(full.status).toBe(200);
    expect(full.headers['accept-ranges']).toBe('bytes');
    expect(Number(full.headers['content-length'])).toBe(samplePayload.length);
    expect(full.body.equals(samplePayload)).toBe(true);

    const partial = await rawHttp(port, 'GET', '/sample.txt', undefined, {
      Range: 'bytes=0-127',
    });
    expect(partial.status).toBe(206);
    expect(partial.headers['content-range']).toBe(`bytes 0-127/${samplePayload.length}`);
    expect(partial.body.length).toBe(128);
    expect(partial.body.equals(samplePayload.subarray(0, 128))).toBe(true);

    const badRange = await rawHttp(port, 'GET', '/sample.txt', undefined, {
      Range: 'bytes=99999999-',
    });
    expect(badRange.status).toBe(416);

    const head = await rawHttp(port, 'HEAD', '/sample.txt');
    expect(head.status).toBe(200);
    expect(Number(head.headers['content-length'])).toBe(samplePayload.length);
    expect(head.body.length).toBe(0);

    // Removed legacy audio narration route must return 404 cleanly
    const legacyNarration = await rawHttp(port, 'GET', '/api/narration');
    expect(legacyNarration.status).toBe(404);
  });

  it('serves live kernel metrics over GET /api/metrics and GET /api/state', async () => {
    const metricsRes = await rawHttp(port, 'GET', '/api/metrics');
    expect(metricsRes.status).toBe(200);
    const metricsPayload = JSON.parse(metricsRes.body.toString('utf8')) as {
      kernelMetrics: KernelMetrics;
    };
    expect(metricsPayload.kernelMetrics.baselineCommit).toBe(MONOLITHIC_BASELINE.commit);
    expect(metricsPayload.kernelMetrics.source.files).toBeGreaterThanOrEqual(30);
    expect(metricsPayload.kernelMetrics.source.lines).toBeGreaterThan(5000);

    const stateRes = await rawHttp(port, 'GET', '/api/state');
    expect(stateRes.status).toBe(200);
    const statePayload = JSON.parse(stateRes.body.toString('utf8')) as {
      snapshot: { cpus: number };
      kernelMetrics: KernelMetrics;
    };
    expect(statePayload.snapshot.cpus).toBe(3);
    expect(statePayload.kernelMetrics.source.lines).toBe(
      metricsPayload.kernelMetrics.source.lines
    );
  });
});

// ---- Kernel ELF64 Parser & Source LOC Metrics ----

// Synthetic little-endian ELF64 builder for clean, polluted, and stripped tests.
function buildSyntheticElf64(opts: {
  textSize: number;
  rodataSize?: number;
  dataSize?: number;
  bssSize?: number;
  includeSymtab?: boolean;
  symbols?: Array<{ name: string; type?: number; shndx?: number }>;
}): Buffer {
  // Build minimal valid ELF64 LE binary with section headers at the end
  const includeSymtab = opts.includeSymtab !== false;
  const shNames = ['', '.text', '.rodata', '.data', '.bss', '.shstrtab'];
  if (includeSymtab) shNames.push('.symtab', '.strtab');

  const shstrOffsets = new Map<string, number>();
  const shstrChunks: Buffer[] = [];
  let curOff = 0;
  for (const name of shNames) {
    shstrOffsets.set(name, curOff);
    const b = Buffer.from(name + '\0', 'utf8');
    shstrChunks.push(b);
    curOff += b.length;
  }
  const shstrBuf = Buffer.concat(shstrChunks);

  // Build .strtab and .symtab
  const strChunks: Buffer[] = [Buffer.from('\0')];
  let strOff = 1;
  const symEntries: Buffer[] = [Buffer.alloc(24)]; // index 0: STN_UNDEF
  for (const sym of opts.symbols ?? []) {
    const nameOff = strOff;
    const b = Buffer.from(sym.name + '\0', 'utf8');
    strChunks.push(b);
    strOff += b.length;
    const entry = Buffer.alloc(24);
    entry.writeUInt32LE(nameOff, 0);
    entry[4] = (1 << 4) | ((sym.type ?? 2) & 0x0f); // STB_GLOBAL | st_type
    entry.writeUInt16LE(sym.shndx ?? 1, 6);
    symEntries.push(entry);
  }
  const strtabBuf = Buffer.concat(strChunks);
  const symtabBuf = Buffer.concat(symEntries);

  // Lay out payload sections after 64-byte ELF header (virtual sizes for .text/.rodata/.data/.bss
  // only need sh_size in section headers; place shstrtab/symtab/strtab at real offsets).
  const shstrFileOff = 64;
  const symtabFileOff = shstrFileOff + shstrBuf.length;
  const strtabFileOff = symtabFileOff + (includeSymtab ? symtabBuf.length : 0);
  const shoff = strtabFileOff + (includeSymtab ? strtabBuf.length : 0);
  const shnum = shNames.length;
  const shstrndx = 5;

  const totalSize = shoff + shnum * 64;
  const out = Buffer.alloc(totalSize);

  // ELF64 header
  out[0] = 0x7f;
  out[1] = 0x45;
  out[2] = 0x4c;
  out[3] = 0x46;
  out[4] = 2; // ELFCLASS64
  out[5] = 1; // ELFDATA2LSB
  out[6] = 1; // EV_CURRENT
  out.writeUInt16LE(2, 16); // ET_EXEC
  out.writeUInt32LE(1, 20); // EV_CURRENT
  out.writeBigUInt64LE(BigInt(shoff), 40);
  out.writeUInt16LE(64, 52); // e_ehsize
  out.writeUInt16LE(64, 58); // e_shentsize
  out.writeUInt16LE(shnum, 60);
  out.writeUInt16LE(shstrndx, 62);

  shstrBuf.copy(out, shstrFileOff);
  if (includeSymtab) {
    symtabBuf.copy(out, symtabFileOff);
    strtabBuf.copy(out, strtabFileOff);
  }

  const writeSh = (
    idx: number,
    name: string,
    type: number,
    offset: number,
    size: number,
    link = 0,
    entsize = 0
  ) => {
    const base = shoff + idx * 64;
    out.writeUInt32LE(shstrOffsets.get(name) ?? 0, base);
    out.writeUInt32LE(type, base + 4);
    out.writeBigUInt64LE(BigInt(offset), base + 24);
    out.writeBigUInt64LE(BigInt(size), base + 32);
    out.writeUInt32LE(link, base + 40);
    out.writeBigUInt64LE(BigInt(entsize), base + 56);
  };

  writeSh(0, '', 0, 0, 0);
  writeSh(1, '.text', 1, 0, opts.textSize);
  writeSh(2, '.rodata', 1, 0, opts.rodataSize ?? 0);
  writeSh(3, '.data', 1, 0, opts.dataSize ?? 0);
  writeSh(4, '.bss', 8, 0, opts.bssSize ?? 0);
  writeSh(5, '.shstrtab', 3, shstrFileOff, shstrBuf.length);
  if (includeSymtab) {
    writeSh(6, '.symtab', 2, symtabFileOff, symtabBuf.length, 7, 24);
    writeSh(7, '.strtab', 3, strtabFileOff, strtabBuf.length);
  }
  return out;
}

describe('kernel-metrics live ELF64 parser & src/kernel LOC scanner', () => {
  it('counts lines with Python splitlines parity and formats KiB/percentages cleanly', () => {
    expect(countTextLines('')).toBe(0);
    expect(countTextLines('\n')).toBe(1);
    expect(countTextLines('a\nb\n')).toBe(2);
    expect(countTextLines('a\nb')).toBe(2);
    expect(countTextLines('a\r\nb\r\n')).toBe(2);

    expect(formatKib(53248)).toBe('52.0 KiB');
    expect(formatKib(81920)).toBe('80.0 KiB');
    expect(formatSignedPct(-0.01)).toBe('0.0%');
    expect(formatSignedPct(-9.3)).toBe('-9.3%');
    expect(formatSignedPct(7.7)).toBe('+7.7%');
  });

  it('parses clean, polluted, stripped, and malformed ELF64 binaries accurately', () => {
    const cleanElf = buildSyntheticElf64({
      textSize: 49152,
      rodataSize: 12345,
      dataSize: 32,
      bssSize: 65536,
      symbols: [
        { name: '_entry' },
        { name: 'main' },
        { name: 'ipc_call' },
        { name: 'early_putc' }, // allowed symbol
        { name: 'consputc' }, // allowed symbol
        { name: 'uartputc_sync' }, // allowed symbol
        { name: '$x' }, // mapping symbol ignored
        { name: 'ipc.c', type: 4 }, // STT_FILE ignored
        { name: '.text', type: 3 }, // STT_SECTION ignored
        { name: 'vfs_open', shndx: 0 }, // SHN_UNDEF ignored
      ],
    });
    const clean = parseKernelElfBuffer(cleanElf);
    expect(clean.textBytes).toBe(49152);
    expect(clean.rodataBytes).toBe(12345);
    expect(clean.dataBytes).toBe(32);
    expect(clean.bssBytes).toBe(65536);
    expect(clean.symbolGate).toEqual({
      rulesChecked: 9,
      rulesTotal: 9,
      definedSymbols: 6,
      violations: [],
      passed: true,
    });

    const pollutedElf = buildSyntheticElf64({
      textSize: 57344,
      symbols: [
        { name: 'ext2_read' },
        { name: 'fat32_mount' },
        { name: 'vfs_open' },
        { name: 'namei' },
        { name: 'bread' },
        { name: 'commit' },
        { name: 'virtio_disk_rw' },
        { name: 'uartintr' },
        { name: 'procdump' },
      ],
    });
    const polluted = parseKernelElfBuffer(pollutedElf);
    expect(polluted.symbolGate.passed).toBe(false);
    expect(polluted.symbolGate.violations).toHaveLength(9);
    expect(new Set(polluted.symbolGate.violations.map((v) => v.category)).size).toBe(9);

    const strippedElf = buildSyntheticElf64({
      textSize: 40960,
      includeSymtab: false,
    });
    const stripped = parseKernelElfBuffer(strippedElf);
    expect(stripped.textBytes).toBe(40960);
    expect(stripped.symbolGate.rulesChecked).toBe(0);
    expect(stripped.symbolGate.passed).toBe(false);

    expect(() => parseKernelElfBuffer(Buffer.alloc(16))).toThrow(/too small/i);
    expect(() => parseKernelElfBuffer(Buffer.alloc(128))).toThrow(/magic/i);
  });

  it('reads live src/kernel LOC and gracefully handles missing build ELFs', () => {
    const src = readKernelSourceMetrics(REPO_ROOT);
    expect(src.files).toBeGreaterThanOrEqual(30);
    expect(src.lines).toBeGreaterThan(5000);
    expect(src.headerFiles).toBeGreaterThan(10);
    expect(src.headerLines).toBeGreaterThan(500);
    expect(src.subsystems.reduce((s, x) => s + x.files, 0)).toBe(src.files);
    expect(src.subsystems.reduce((s, x) => s + x.lines, 0)).toBe(src.lines);
    expect(src.deltaLines).toBe(src.lines - MONOLITHIC_BASELINE.sourceLines);

    const emptyRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'xv6-metrics-empty-'));
    try {
      const m = readKernelMetrics(emptyRoot);
      expect(m.source.files).toBe(0);
      expect(m.source.lines).toBe(0);
      expect(m.elf.riscv.available).toBe(false);
      expect(m.elf.loongarch.available).toBe(false);
    } finally {
      fs.rmSync(emptyRoot, { recursive: true, force: true });
    }

    // When compiled dual-arch ELFs exist in build/, verify live parsing matches 9/9 gate
    const live = readKernelMetrics(REPO_ROOT);
    for (const arch of ['riscv', 'loongarch'] as const) {
      const elfAbs = path.join(REPO_ROOT, 'build', arch, 'kernel', 'kernel');
      if (fs.existsSync(elfAbs)) {
        expect(live.elf[arch].available).toBe(true);
        expect(live.elf[arch].textBytes).toBeGreaterThan(0);
        expect(live.elf[arch].textBytes! % 4096).toBe(0);
        expect(live.elf[arch].symbolGate.rulesTotal).toBe(9);
        expect(live.elf[arch].symbolGate.rulesChecked).toBe(9);
        expect(live.elf[arch].symbolGate.passed).toBe(true);
        expect(live.elf[arch].symbolGate.definedSymbols).toBeGreaterThan(200);
        expect(live.elf[arch].symbolGate.violations).toEqual([]);
      }
    }
  });
});
