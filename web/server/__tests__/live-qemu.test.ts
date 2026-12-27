// SPDX-License-Identifier: BSD-2-Clause
// Live dual-architecture QEMU integration tests for QemuSession + FsBridge.
// Runs when RUN_LIVE_QEMU=1 (e.g. `npm run test:live`).

import path from 'node:path';
import { afterAll, describe, expect, it } from 'vitest';
import type { Arch } from '../../shared/protocol.js';
import { FsBridge } from '../fs-bridge.js';
import { readKernelMetrics } from '../kernel-metrics.js';
import { QemuSession } from '../qemu-session.js';
import {
  createIpcDemoLineTimings,
  parseInvariantOutput,
  parseIpcDemoOutput,
  parseVfsBenchOutput,
  recordIpcDemoTimingLine,
} from '../telemetry-parser.js';

const REPO_ROOT = path.resolve(import.meta.dirname, '..', '..', '..');
const LIVE = process.env.RUN_LIVE_QEMU === '1';

describe.skipIf(!LIVE)('live dual-arch QEMU bridge', () => {
  const session = new QemuSession(REPO_ROOT);
  const fsBridge = new FsBridge(session);

  afterAll(async () => {
    await session.stop();
  });

  for (const arch of ['riscv', 'loongarch'] as Arch[]) {
    it(
      `verifies ${arch}: boot 10 core PIDs, mount/write/copy/fsck, kill all daemons + TCB protection (init/procd), and crash-loop fuse`,
      async () => {
        const metrics = readKernelMetrics(REPO_ROOT);
        expect(metrics.source.files).toBeGreaterThanOrEqual(30);
        expect(metrics.source.lines).toBeGreaterThan(5000);
        expect(metrics.elf[arch].available).toBe(true);
        expect(metrics.elf[arch].textBytes).toBeGreaterThan(0);
        expect(metrics.elf[arch].symbolGate.rulesTotal).toBe(9);
        expect(metrics.elf[arch].symbolGate.passed).toBe(true);
        expect(metrics.elf[arch].symbolGate.violations).toEqual([]);

        const snap = await session.start(arch, 'test');
        expect(snap.ready).toBe(true);
        expect(snap.arch).toBe(arch);
        expect(snap.services.init.pid).toBe(1);
        expect(snap.services.procd.pid).toBeGreaterThan(1);
        expect(snap.services.timerd.pid).toBeGreaterThan(1);
        expect(snap.services.vfsd.pid).toBeGreaterThan(1);
        expect(snap.services.ext2d.pid).toBeGreaterThan(1);
        expect(snap.services.virtio_diskd.pid).toBeGreaterThan(1);
        expect(snap.shPid).toBeGreaterThan(1);

        // 1. Mount ext2 + fat32, write (with/without trailing \n, empty, UTF-8),
        //    copy across volumes, reject self-copy & invalid paths, verify fsck & snapshot sync
        const mounted = await fsBridge.mountAll();
        expect(mounted.ext2).toBe(true);
        expect(mounted.fat32).toBe(true);

        const shPidBeforeWrites = session.getSnapshot().shPid;
        await fsBridge.writeFile('/mnt/proof.txt', 'hello-dual-arch\n');
        const readBack = await fsBridge.readFile('/mnt/proof.txt');
        expect(readBack.content).toBe('hello-dual-arch\n');

        // Saving content without trailing newline must NOT kill sh via double Ctrl-D
        await fsBridge.writeFile('/mnt/no_nl.txt', 'exact-without-newline');
        const readNoNl = await fsBridge.readFile('/mnt/no_nl.txt');
        expect(readNoNl.content).toBe('exact-without-newline');
        await session.execCommand('echo CHECK_SH_ALIVE', { syncProcsAfter: true });
        expect(session.getSnapshot().shPid).toBe(shPidBeforeWrites);

        // Empty file & multi-byte UTF-8 Chinese round-trip (zero U+FFFD corruption)
        await fsBridge.writeFile('/mnt/empty.txt', '');
        expect((await fsBridge.readFile('/mnt/empty.txt')).content).toBe('');

        const utf8Payload = '你好，HN-xv6 双架构微内核！\nLine 2: 硬件 DMA 静默 ✓\n';
        await fsBridge.writeFile('/mnt/utf8.txt', utf8Payload);
        expect((await fsBridge.readFile('/mnt/utf8.txt')).content).toBe(utf8Payload);

        // Reject invalid path write (without executing content in sh), control chars, self-copy, bad ls
        await expect(
          fsBridge.writeFile('/mnt/no_such_dir/x.txt', 'echo SHOULD_NOT_EXEC\n')
        ).rejects.toThrow();
        await expect(fsBridge.writeFile('/mnt/bad.txt', 'a\x04echo pwn')).rejects.toThrow();
        await expect(fsBridge.copyFile('/mnt/proof.txt', '/mnt/proof.txt')).rejects.toThrow();
        await expect(fsBridge.listDir('/mnt/no_such_dir')).rejects.toThrow();

        // Ctrl-A escape in execCommand must be neutralized (QEMU stays alive)
        const ctrlARes = await session.execCommand('echo SAFE\x01xOK');
        expect(ctrlARes.body).toContain('SAFE xOK');
        expect(session.getSnapshot().ready).toBe(true);

        // Partial uncommitted terminal input must be cleared before programmatic commands
        session.sendRawStdin('leftover_prefix');
        const lsAfterPartial = await fsBridge.listDir('/mnt');
        expect(lsAfterPartial.some((e) => e.name === 'proof.txt')).toBe(true);

        await fsBridge.copyFile('/mnt/proof.txt', '/fat/copy.txt');
        const fatRead = await fsBridge.readFile('/fat/copy.txt');
        expect(fatRead.content).toBe('hello-dual-arch\n');

        const rejectedFsck = await fsBridge.runFsck('ext2');
        expect(rejectedFsck.ok).toBe(false);
        expect(rejectedFsck.mountedRejected).toBe(true);
        expect(session.getSnapshot().volumes.ext2.lastFsck?.mountedRejected).toBe(true);

        const cycle = await fsBridge.runFsckCycle('ext2');
        expect(cycle.umounted).toBe(true);
        expect(cycle.fsck.ok).toBe(true);
        expect(cycle.remounted).toBe(true);
        expect(session.getSnapshot().volumes.ext2.lastFsck?.ok).toBe(true);

        // 2. Kill ext2d -> FAT32 untouched, /mnt auto-remounted with data intact
        const kExt2 = await session.killService('ext2d');
        expect(kExt2.outcome).toBe('restarted');
        expect(kExt2.newPid).not.toBe(kExt2.oldPid);
        expect((await fsBridge.readFile('/fat/copy.txt')).content.trim()).toBe('hello-dual-arch');
        expect((await fsBridge.readFile('/mnt/proof.txt')).content.trim()).toBe('hello-dual-arch');

        // 3. Kill virtio_diskd -> DMA quiesce + transparent recovery
        const kBlk = await session.killService('virtio_diskd');
        expect(kBlk.outcome).toBe('restarted');
        expect((await fsBridge.readFile('/mnt/proof.txt')).content.trim()).toBe('hello-dual-arch');

        // 4. Kill PID 1 (init) & procd -> both protected user-space TCB
        const kInit = await session.killService('init');
        expect(kInit.outcome).toBe('protected');
        expect(session.getSnapshot().services.init.pid).toBe(1);

        const procdPid = session.getSnapshot().services.procd.pid;
        const kProcd = await session.killService('procd');
        expect(kProcd.outcome).toBe('protected');
        expect(session.getSnapshot().services.procd.pid).toBe(procdPid);
        await expect(session.crashLoopService('procd')).rejects.toThrow(/procd/);

        // 5. Kill sh, timerd (0-tick), consoled, uartd, xv6fsd, then vfsd -> ensure shell & PIDs stay in sync
        const shRestartsBefore = session.getSnapshot().shRestartCount;
        const kSh = await session.killShell();
        expect(kSh.outcome).toBe('restarted');
        expect(kSh.newPid).not.toBe(kSh.oldPid);
        expect(session.getSnapshot().shRestartCount).toBe(shRestartsBefore + 1);

        const kTimer = await session.killService('timerd');
        expect(kTimer.outcome).toBe('restarted');
        expect(kTimer.newPid).not.toBe(kTimer.oldPid);

        const kCons = await session.killService('consoled');
        expect(kCons.outcome).toBe('restarted');
        expect(kCons.newPid).not.toBe(kCons.oldPid);

        const kUart = await session.killService('uartd');
        expect(kUart.outcome).toBe('restarted');
        expect(kUart.newPid).not.toBe(kUart.oldPid);

        const kXv6 = await session.killService('xv6fsd');
        expect(kXv6.outcome).toBe('restarted');
        expect(kXv6.newPid).not.toBe(kXv6.oldPid);

        const kVfs = await session.killService('vfsd');
        expect(kVfs.outcome).toBe('restarted');
        expect(kVfs.newPid).not.toBe(kVfs.oldPid);
        const pingEcho = await session.execCommand('echo POST_VFSD_OK');
        expect(pingEcho.body).toContain('POST_VFSD_OK');

        // 6. Run ipctest (19/19), dvmmaptest+pmemtest, fscktest + svcrecovertest (which print
        // inline `init: restarted ...` across all 8 restartable services), then immediately kill
        // fat32d and ext2d via killService to prove PIDs never desync or hang in `recovering`.
        const ipcRun = await session.execCommand('ipctest', { timeoutMs: 45000 });
        expect(parseInvariantOutput('ipctest', ipcRun.body).passed).toBe(true);

        const devPermRun = await session.execCommand('dvmmaptest; pmemtest', { timeoutMs: 25000 });
        expect(parseInvariantOutput('dvmmap_pmem', devPermRun.body).passed).toBe(true);

        const fsckRun = await session.execCommand('fscktest', {
          timeoutMs: 45000,
          syncProcsAfter: true,
          resetNonRootMountsAfter: true,
        });
        expect(fsckRun.body).toContain('fscktest: ALL_OK');

        // Wait for init's 5s rapid-restart window to cool down after fscktest
        // before launching svcrecovertest (which uses 5/5 ext2d restarts).
        await session.waitCrashWindowCooldown();

        const svcRecRun = await session.execCommand('svcrecovertest', {
          timeoutMs: 120000,
          syncProcsAfter: true,
          resetNonRootMountsAfter: true,
        });
        expect(svcRecRun.body).toContain('svcrecovertest: ALL_OK');

        const kFatAfterTest = await session.killService('fat32d');
        expect(kFatAfterTest.outcome).toBe('restarted');
        expect(kFatAfterTest.newPid).not.toBe(kFatAfterTest.oldPid);

        const kExtAfterTest = await session.killService('ext2d');
        expect(kExtAfterTest.outcome).toBe('restarted');
        expect(kExtAfterTest.newPid).not.toBe(kExtAfterTest.oldPid);

        // 7. Quick vfsbench parse check + live ipcdemo all (5 IPC lab experiments)
        const bench = await session.execCommand('vfsbench /b.tmp 1 64', { timeoutMs: 25000 });
        const parsed = parseVfsBenchOutput(bench.body);
        expect(parsed).not.toBeNull();
        expect(parsed!.iters).toBe(1);

        const ipcTimings = createIpcDemoLineTimings();
        const demoRun = await session.execCommand('ipcdemo all', {
          timeoutMs: 35000,
          onLine: (line, nowMs) => recordIpcDemoTimingLine(ipcTimings, line, nowMs),
        });
        const demoCases = parseIpcDemoOutput(demoRun.body, arch, ipcTimings, demoRun.wallMs);
        expect(demoCases.map((c) => c.id)).toEqual(['badge', 'topo', 'grant', 'async', 'bench']);
        for (const c of demoCases) {
          expect(c.passed, `${arch} ipcdemo ${c.id}`).toBe(true);
          expect(c.actors.length).toBeGreaterThanOrEqual(2);
          expect(c.checks.length).toBeGreaterThanOrEqual(2);
        }
        const topoCase = demoCases.find((c) => c.id === 'topo')!;
        expect(topoCase.checks.find((k) => k.id === 'up_call_topo')?.rc).toBe(-7);
        expect(topoCase.checks.find((k) => k.id === 'tier_monotonic_deny')?.ok).toBe(true);
        const grantCase = demoCases.find((c) => c.id === 'grant')!;
        expect(grantCase.checks.find((k) => k.id === 'grant_write_ro_deny')?.rc).toBe(-4);
        expect(grantCase.checks.find((k) => k.id === 'grant_post_reply_revoke')?.rc).toBe(-2);
        const asyncCase = demoCases.find((c) => c.id === 'async')!;
        expect(asyncCase.metrics.find((m) => m.key === 'async_pipeline')?.extra?.order).toBe(
          '5,4,3,2,1,0'
        );
        expect(asyncCase.checks.find((k) => k.id === 'async_crash_dead')?.rc).toBe(-2);
        const benchCase = demoCases.find((c) => c.id === 'bench')!;
        expect(benchCase.metrics).toHaveLength(2);
        expect(benchCase.metrics[0].wallMs).toBeGreaterThan(0);
        expect(benchCase.metrics[1].wallMs).toBeGreaterThan(0);

        // Verify ipcdemo leak-freedom across 3 consecutive runs (zero endpoint/proc/async leaks)
        for (let r = 0; r < 2; r++) {
          const repeatDemo = await session.execCommand('ipcdemo all', { timeoutMs: 35000 });
          const repCases = parseIpcDemoOutput(repeatDemo.body, arch, undefined, repeatDemo.wallMs);
          expect(repCases.length).toBe(5);
          expect(repCases.every((c) => c.passed)).toBe(true);
        }

        // 8. Rapid-kill crash-loop circuit breaker on ext2d
        const fuse = await session.crashLoopService('ext2d');
        expect(fuse.fused).toBe(true);
        expect(session.getSnapshot().services.ext2d.status).toBe('fused');

        // Shell and root remain alive after ext2d circuit break!
        const stillAlive = await session.execCommand('echo SHELL_ALIVE_AFTER_FUSE');
        expect(stillAlive.body).toContain('SHELL_ALIVE_AFTER_FUSE');
      },
      180000
    );

    it(
      `verifies ${arch}: console-plane crash-loop fusing (vfsd & consoled) and concurrent reset serialization`,
      async () => {
        // Concurrent start() calls must serialize cleanly without throwing or leaking QEMU
        const [s1, s2] = await Promise.all([
          session.start(arch, 'race-1'),
          session.start(arch, 'race-2'),
        ]);
        expect(s1.ready).toBe(true);
        expect(s2.ready).toBe(true);

        // Full 8-daemon avalanche kill (2 back-to-back rounds): only kernel + PID 1 init + procd survive,
        // init respawns all 8 restartable daemons + fresh sh, and all 3 volumes remount with data intact.
        await fsBridge.mountAll();
        await fsBridge.writeFile('/mnt/av_live.txt', 'survives-avalanche\n');
        await fsBridge.writeFile('/fat/av_live.txt', 'fat-survives\n');
        const procdPidBeforeAv = session.getSnapshot().services.procd.pid;

        for (let round = 1; round <= 2; round++) {
          const av = await session.avalancheKillAll();
          expect(av.killedCount).toBe(8);
          expect(av.recoveredCount).toBe(8);
          expect(av.newShPid).not.toBe(av.oldShPid);
          for (const d of av.services) {
            expect(d.status).toBe('healthy');
            expect(d.newPid).not.toBeNull();
            expect(d.newPid).not.toBe(d.oldPid);
          }
          expect(session.getSnapshot().services.init.pid).toBe(1);
          expect(session.getSnapshot().services.procd.pid).toBe(procdPidBeforeAv);
        }

        const remounted = await fsBridge.mountAll();
        expect(remounted.ext2).toBe(true);
        expect(remounted.fat32).toBe(true);
        expect((await fsBridge.readFile('/mnt/av_live.txt')).content).toBe('survives-avalanche\n');
        expect((await fsBridge.readFile('/fat/av_live.txt')).content).toBe('fat-survives\n');

        // Crash-loop vfsd (init suppresses log when console_alive()==0; procdump confirms fusion)
        await session.waitCrashWindowCooldown();
        const vfsFuse = await session.crashLoopService('vfsd');
        expect(vfsFuse.fused).toBe(true);
        expect(session.getSnapshot().services.vfsd.status).toBe('fused');
        expect(session.getSnapshot().services.vfsd.pid).toBeNull();

        // Fail-fast check: execCommand must reject immediately (<1s), never hang 20s when vfsd is fused
        const tFail = Date.now();
        await expect(session.execCommand('echo SHOULD_FAIL_FAST')).rejects.toThrow(/熔断/);
        expect(Date.now() - tFail).toBeLessThan(1000);

        // Avalanche must refuse cleanly while any service is fused
        await expect(session.avalancheKillAll()).rejects.toThrow();

        // Reboot clean & crash-loop consoled (UART/Ctrl-P silent; bridge detects fusion cleanly)
        await session.start(arch, 'fuse-consoled');
        const consFuse = await session.crashLoopService('consoled');
        expect(consFuse.fused).toBe(true);
        expect(session.getSnapshot().services.consoled.status).toBe('fused');
        expect(session.getSnapshot().services.consoled.pid).toBeNull();
      },
      150000
    );
  }
});
