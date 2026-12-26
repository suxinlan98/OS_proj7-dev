// SPDX-License-Identifier: BSD-2-Clause
// Unit tests for telemetry-parser, source-reader security boundaries, and fs-bridge validation.

import http from 'node:http';
import path from 'node:path';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import {
  KERNEL_SOURCES,
  SERVICE_CATALOG,
  SH_SOURCES,
  TOPO_SOURCE_LINK,
  type SourceLink,
} from '../../shared/catalog.js';
import { validateGuestPath, validateTextContent } from '../fs-bridge.js';
import { createConsoleServer } from '../index.js';
import { extractCommandBody } from '../qemu-session.js';
import { readRepoSource, SourceAccessError } from '../source-reader.js';
import {
  inferCommandPulses,
  parseInvariantOutput,
  parseLsOutput,
  parseTelemetryLine,
  parseVfsBenchOutput,
  TelemetryStreamParser,
} from '../telemetry-parser.js';

const REPO_ROOT = path.resolve(import.meta.dirname, '..', '..', '..');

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

    expect(parseTelemetryLine('4 brecv  virtio_diskd')).toEqual({
      kind: 'procdump_row',
      pid: 4,
      procState: 'brecv',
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
  });
});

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

describe('source-reader security whitelist', () => {
  it('resolves dynamic symbol anchors and verifies every catalog SourceLink against live src/', () => {
    const allLinks: SourceLink[] = [
      TOPO_SOURCE_LINK,
      ...SH_SOURCES,
      ...KERNEL_SOURCES('riscv'),
      ...KERNEL_SOURCES('loongarch'),
      ...Object.values(SERVICE_CATALOG).flatMap((svc) => [
        ...svc.sources('riscv'),
        ...svc.sources('loongarch'),
      ]),
    ];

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
    expect(shBlock).toContain('close_all_except_list');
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
  const app = createConsoleServer({ repoRoot: REPO_ROOT, autoBoot: false });
  let port = 0;

  beforeAll(async () => {
    await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
    const addr = app.server.address();
    if (!addr || typeof addr === 'string') throw new Error('Failed to bind test server');
    port = addr.port;
  });

  afterAll(async () => {
    await app.shutdown();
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
  });

  it('serves audio assets with Content-Length, Accept-Ranges, HTTP 206 Range, and HEAD support', async () => {
    const full = await rawHttp(port, 'GET', '/audio/cue_01.mp3');
    expect(full.status).toBe(200);
    expect(full.headers['accept-ranges']).toBe('bytes');
    expect(Number(full.headers['content-length'])).toBe(full.body.length);
    expect(full.body.length).toBeGreaterThan(1024);

    const partial = await rawHttp(port, 'GET', '/audio/cue_01.mp3', undefined, {
      Range: 'bytes=0-1023',
    });
    expect(partial.status).toBe(206);
    expect(partial.headers['content-range']).toBe(`bytes 0-1023/${full.body.length}`);
    expect(partial.body.length).toBe(1024);
    expect(partial.body.equals(full.body.subarray(0, 1024))).toBe(true);

    const badRange = await rawHttp(port, 'GET', '/audio/cue_01.mp3', undefined, {
      Range: 'bytes=99999999-',
    });
    expect(badRange.status).toBe(416);

    const head = await rawHttp(port, 'HEAD', '/audio/cue_01.mp3');
    expect(head.status).toBe(200);
    expect(Number(head.headers['content-length'])).toBe(full.body.length);
    expect(head.body.length).toBe(0);
  });
});
