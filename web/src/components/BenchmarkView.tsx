// SPDX-License-Identifier: BSD-2-Clause
// View 03: Dual-Architecture Performance Benchmarks (vs monolithic c4efc2f)
// and 4-chip Live Microkernel Core Invariant Verification.

import { useState } from 'react';
import {
  ARCH_PROFILES,
  BENCHMARK_BASELINES,
  formatKib,
  formatSignedPct,
  INVARIANT_TESTS,
} from '../../shared/catalog';
import type {
  Arch,
  BenchResult,
  InvariantResult,
  InvariantTestId,
  KernelArchElfMetrics,
  KernelMetrics,
  SessionSnapshot,
  VolumeId,
} from '../../shared/protocol';

interface BenchmarkViewProps {
  arch: Arch;
  snapshot: SessionSnapshot | null;
  kernelMetrics: KernelMetrics | null;
  refreshingMetrics: boolean;
  liveBench: Partial<Record<`${Arch}:${VolumeId}`, BenchResult>>;
  invariantResults: Partial<Record<`${Arch}:${InvariantTestId}`, InvariantResult>>;
  runningInvariant: InvariantTestId | null;
  onRefreshMetrics: () => Promise<void>;
  onRunBench: (target: VolumeId | 'all') => Promise<void>;
  onRunInvariant: (test: InvariantTestId) => Promise<void>;
}

function deltaToneClass(deltaPct: number | null): string {
  if (deltaPct === null) return 'danger';
  if (Math.abs(deltaPct) < 0.05) return 'neutral';
  return deltaPct < 0 ? 'good' : 'warn';
}

// .rodata embeds only PID 1 init after the 9 services moved into userland CPIO.
function formatElfTooltip(elf: KernelArchElfMetrics, baselineCommit: string): string {
  if (!elf.available || elf.textBytes === null) {
    return `${elf.elfPath}：${elf.error ?? '未构建'}`;
  }
  const parts = [
    `实读 ${elf.elfPath}`,
    `.text ${elf.textBytes.toLocaleString('en-US')} B (${formatKib(elf.textBytes)})`,
  ];
  if (elf.rodataBytes !== null) {
    parts.push(`.rodata ${formatKib(elf.rodataBytes)} (仅嵌 PID 1 init，9 服务 CPIO 已迁入用户态)`);
  }
  if (elf.dataBytes !== null) {
    parts.push(`.data ${elf.dataBytes.toLocaleString('en-US')} B`);
  }
  if (elf.bssBytes !== null) {
    parts.push(`.bss ${formatKib(elf.bssBytes)}`);
  }
  parts.push(
    `基线 ${baselineCommit}: ${elf.baselineTextBytes.toLocaleString('en-US')} B (${formatKib(elf.baselineTextBytes)})`
  );
  return parts.join(' · ');
}

export function BenchmarkView({
  arch,
  snapshot,
  kernelMetrics,
  refreshingMetrics,
  liveBench,
  invariantResults,
  runningInvariant,
  onRefreshMetrics,
  onRunBench,
  onRunInvariant,
}: BenchmarkViewProps) {
  const [selectedBenchVol, setSelectedBenchVol] = useState<VolumeId | 'all'>('ext2');
  const [expandedRaw, setExpandedRaw] = useState<InvariantTestId | null>(null);

  const busy = Boolean(snapshot?.busy);
  const ready = Boolean(snapshot?.ready);
  const profile = ARCH_PROFILES[arch];

  const srcMetrics = kernelMetrics?.source ?? null;
  const rvElf = kernelMetrics?.elf.riscv ?? null;
  const laElf = kernelMetrics?.elf.loongarch ?? null;

  const builtElfs = [rvElf, laElf].filter(
    (e): e is KernelArchElfMetrics => Boolean(e && e.available)
  );
  const allViolations = builtElfs.flatMap((e) =>
    e.symbolGate.violations.map((v) => `${e.arch === 'riscv' ? 'RV64' : 'LA64'}:${v.symbol} (${v.category})`)
  );
  const totalRules = rvElf?.symbolGate.rulesTotal ?? 9;
  // Stripped ELFs lack .symtab and fail closed instead of passing the symbol gate.
  const gateCheckedAll =
    builtElfs.length > 0 && builtElfs.every((e) => e.symbolGate.rulesChecked === e.symbolGate.rulesTotal);

  const sourceTooltip = srcMetrics
    ? `实时扫描 src/kernel/**/*.{c,S}：${srcMetrics.subsystems
        .map((s) => `${s.name} ${s.lines.toLocaleString('en-US')} (${s.files})`)
        .join(' · ')}；另含 .h 头文件 ${srcMetrics.headerFiles} 文件 ${srcMetrics.headerLines.toLocaleString('en-US')} 行`
    : '正在扫描 src/kernel/**/*.{c,S}';

  const gateTooltip =
    builtElfs.length === 0
      ? '尚未检测到已编译的 build/{riscv,loongarch}/kernel/kernel'
      : !gateCheckedAll
        ? '已检测到内核 ELF，但缺少 .symtab 符号表（可能已被 strip），无法完成符号门禁扫描'
        : allViolations.length === 0
          ? `实时解析 ELF .symtab / .strtab，${totalRules}/${totalRules} 类禁用符号（ext2 / fat32 / VFS / xv6fs / bcache / WAL / virtio / UART-console / procd-CPIO-ipc_kcall）均 0 残留：` +
            builtElfs
              .map(
                (e) =>
                  `${e.arch === 'riscv' ? 'RV64' : 'LA64'} ${e.symbolGate.definedSymbols} 个已定义符号`
              )
              .join(' · ')
          : `检测到残留禁用内核符号：${allViolations.join(', ')}`;

  return (
    <>
      <div className="mod-header">
        <div className="mod-title-group">
          <span className="mod-title">双架构性能基准与不变量验真</span>
          <span style={{ fontSize: 11, color: 'var(--ink-muted)', whiteSpace: 'nowrap' }}>
            对照基线 {kernelMetrics?.baselineCommit ?? 'c4efc2f'} · 实读磁盘 ELF/LOC
          </span>
        </div>
        <div style={{ display: 'flex', alignItems: 'center', gap: 8, flexShrink: 0 }}>
          <button
            type="button"
            className="chip-btn"
            style={{ whiteSpace: 'nowrap', flexShrink: 0 }}
            disabled={refreshingMetrics}
            onClick={() => void onRefreshMetrics()}
            title="立即重新扫描 src/kernel/**/*.{c,S} 并解析 build/{riscv,loongarch}/kernel/kernel ELF .text 与符号表"
          >
            {refreshingMetrics ? '实读中…' : '↻ 实读 ELF/LOC'}
          </button>
          <span
            style={{
              fontFamily: 'var(--font-mono)',
              fontSize: 11,
              color: 'var(--ink-secondary)',
              whiteSpace: 'nowrap',
            }}
          >
            {profile.shortLabel} · {profile.blkBus} · {profile.irqCtrl}
          </span>
        </div>
      </div>

      <div className="panel-scroll">
        {/* Top Live TCB Summary (read directly from src/kernel and build/<arch>/kernel/kernel ELF) */}
        {/* Anchors Step 07's tcb-live-grid GuideSpotlight */}
        <div className="tcb-summary-grid" data-guide-target="tcb-live-grid">
          <div className="metric-tile" title={sourceTooltip}>
            <span className="metric-label">纯内核源码 (src/kernel)</span>
            <span className="metric-main">
              {srcMetrics
                ? `${srcMetrics.baselineLines.toLocaleString('en-US')} → ${srcMetrics.lines.toLocaleString('en-US')} LOC`
                : '扫描源码中…'}
            </span>
            <span className={`metric-delta ${srcMetrics ? deltaToneClass(srcMetrics.deltaPct) : 'neutral'}`}>
              {srcMetrics
                ? `${formatSignedPct(srcMetrics.deltaPct)} · ${srcMetrics.files} 文件 (基线 ${srcMetrics.baselineFiles})`
                : '实时统计 C / ASM'}
            </span>
          </div>

          <div
            className="metric-tile"
            title={rvElf ? formatElfTooltip(rvElf, kernelMetrics!.baselineCommit) : '实读 RV64 ELF 中…'}
          >
            <span className="metric-label">RV64 内核 .text (实读 ELF)</span>
            <span className="metric-main">
              {!rvElf
                ? '读取 ELF 中…'
                : rvElf.available && rvElf.textBytes !== null
                  ? `${(rvElf.baselineTextBytes / 1024).toFixed(1)} → ${formatKib(rvElf.textBytes)}`
                  : 'ELF 未构建'}
            </span>
            <span className={`metric-delta ${rvElf ? deltaToneClass(rvElf.deltaPct) : 'neutral'}`}>
              {!rvElf
                ? 'build/riscv/kernel/kernel'
                : rvElf.available && rvElf.textBytes !== null
                  ? `${formatSignedPct(rvElf.deltaPct ?? 0)} · ${rvElf.textBytes.toLocaleString('en-US')} B (Sv39)`
                  : '缺少 build/riscv/kernel/kernel'}
            </span>
          </div>

          <div
            className="metric-tile"
            title={laElf ? formatElfTooltip(laElf, kernelMetrics!.baselineCommit) : '实读 LA64 ELF 中…'}
          >
            <span className="metric-label">LA64 内核 .text (实读 ELF)</span>
            <span className="metric-main">
              {!laElf
                ? '读取 ELF 中…'
                : laElf.available && laElf.textBytes !== null
                  ? `${(laElf.baselineTextBytes / 1024).toFixed(1)} → ${formatKib(laElf.textBytes)}`
                  : 'ELF 未构建'}
            </span>
            <span className={`metric-delta ${laElf ? deltaToneClass(laElf.deltaPct) : 'neutral'}`}>
              {!laElf
                ? 'build/loongarch/kernel/kernel'
                : laElf.available && laElf.textBytes !== null
                  ? `${formatSignedPct(laElf.deltaPct ?? 0)} · ${laElf.textBytes.toLocaleString('en-US')} B (4级页表)`
                  : '缺少 build/loongarch/kernel/kernel'}
            </span>
          </div>

          <div className="metric-tile" title={gateTooltip}>
            <span className="metric-label">内核 ELF 符号门禁 (实检)</span>
            <span className="metric-main">
              {!kernelMetrics
                ? '扫描符号表中…'
                : builtElfs.length === 0
                  ? '待构建 ELF'
                  : allViolations.length > 0
                    ? `${allViolations.length} 违规 (门禁失败)`
                    : !gateCheckedAll
                      ? '无 .symtab 符号表'
                      : `0 违规 (${totalRules}/${totalRules} 清零)`}
            </span>
            <span
              className={`metric-delta ${
                !kernelMetrics
                  ? 'neutral'
                  : allViolations.length > 0
                    ? 'danger'
                    : builtElfs.length === 0 || !gateCheckedAll
                      ? 'warn'
                      : 'good'
              }`}
            >
              {!kernelMetrics
                ? '解析 .symtab / .strtab'
                : builtElfs.length === 0
                  ? '请先编译 kernel/kernel'
                  : !gateCheckedAll
                    ? 'ELF 缺少符号表，请使用未 strip 镜像'
                    : builtElfs.length === 2
                      ? `RV64 ${rvElf!.symbolGate.definedSymbols} · LA64 ${laElf!.symbolGate.definedSymbols} 符号实检`
                      : `${builtElfs[0].arch === 'riscv' ? 'RV64' : 'LA64'} ${builtElfs[0].symbolGate.definedSymbols} 符号实检 (单架构)`}
            </span>
          </div>
        </div>

        {/* Middle Dual-Architecture Benchmark Chart + Live vfsbench */}
        <div className="bench-card">
          <div
            style={{
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'space-between',
              gap: 8,
              flexWrap: 'wrap',
            }}
          >
            <div>
              <div style={{ fontWeight: 700, fontSize: 12.5 }}>
                端到端实测对比（越短越快 · 灰条=宏内核基线 c4efc2f · 绿/黑条=纯微内核 · 橙标=本次实机）
              </div>
              <div style={{ fontSize: 11, color: 'var(--ink-muted)' }}>
                基线数据源自 docs/benchmark.md（SMP 3）；可在右侧实机终端即时运行 vfsbench 叠加本次成绩
              </div>
            </div>
            <div style={{ display: 'flex', alignItems: 'center', gap: 6 }}>
              <select
                className="text-input"
                value={selectedBenchVol}
                onChange={(e) =>
                  setSelectedBenchVol(e.target.value as VolumeId | 'all')
                }
                disabled={busy}
              >
                <option value="ext2">ext2 /mnt (3×256K)</option>
                <option value="xv6">xv6fs / (3×128K)</option>
                <option value="fat32">FAT32 /fat (3×256K)</option>
                <option value="all">三卷连续测速</option>
              </select>
              <button
                type="button"
                className="btn-kill"
                style={{ padding: '5px 11px', fontSize: 11.5 }}
                disabled={!ready || busy}
                onClick={() => void onRunBench(selectedBenchVol)}
              >
                ▶ 当前实机运行 vfsbench
              </button>
            </div>
          </div>

          <div>
            <div
              className="bench-row"
              style={{
                fontFamily: 'var(--font-mono)',
                fontSize: 10.5,
                color: 'var(--ink-muted)',
                paddingTop: 0,
              }}
            >
              <span>测试负载</span>
              <span>
                RISC-V 64 {arch === 'riscv' ? '● 当前实机' : ''}
              </span>
              <span>
                LoongArch64 {arch === 'loongarch' ? '● 当前实机' : ''}
              </span>
            </div>

            {BENCHMARK_BASELINES.map((row) => {
              const rvLive = row.volume ? liveBench[`riscv:${row.volume}`] : undefined;
              const laLive = row.volume ? liveBench[`loongarch:${row.volume}`] : undefined;
              const liveBootSec =
                row.id === 'boot' && snapshot?.bootMs
                  ? (snapshot.bootMs / 1000).toFixed(2)
                  : null;

              const renderSide = (
                sideArch: Arch,
                monoSec: number,
                microSec: number,
                speedup: string,
                ticks: string | undefined,
                live?: { wallMs: number; writeTicks?: number; readTicks?: number }
              ) => {
                // Stretch track ceiling if a live run exceeds baseline; floor/cap keeps markers visible.
                const maxRef = Math.max(
                  monoSec,
                  live ? live.wallMs / 1000 : 0
                );
                const microPct = Math.max(4, Math.round((microSec / maxRef) * 100));
                const monoPct = Math.round((monoSec / maxRef) * 100);
                const livePct = live
                  ? Math.min(98, Math.max(2, Math.round((live.wallMs / 1000 / maxRef) * 100)))
                  : null;
                const isActive = arch === sideArch;
                return (
                  <div className="bar-pair">
                    <div
                      style={{
                        display: 'flex',
                        justifyContent: 'space-between',
                        fontFamily: 'var(--font-mono)',
                        fontSize: 10.5,
                      }}
                    >
                      <span>
                        <strong style={{ color: isActive ? 'var(--emerald)' : 'var(--ink)' }}>
                          {microSec.toFixed(2)}s
                        </strong>{' '}
                        <span style={{ color: 'var(--ink-muted)' }}>
                          vs {monoSec.toFixed(2)}s
                          {ticks ? ` (${ticks})` : ''}
                        </span>
                      </span>
                      <span style={{ color: 'var(--emerald)', fontWeight: 700 }}>
                        {speedup}
                      </span>
                    </div>
                    <div className="bar-track" title={`宏内核基线 ${monoSec}s`}>
                      <div
                        className="bar-fill-mono"
                        style={{ width: `${monoPct}%` }}
                      />
                    </div>
                    <div className="bar-track" title={`微内核 ${microSec}s`}>
                      <div
                        className={`bar-fill-micro ${isActive ? 'active-arch' : ''}`}
                        style={{ width: `${microPct}%` }}
                      />
                      {livePct !== null && (
                        <div
                          className="bar-live-marker"
                          style={{ left: `${livePct}%` }}
                          title={`本次实机：${(live!.wallMs / 1000).toFixed(2)}s`}
                        />
                      )}
                    </div>
                    {row.id === 'boot' && isActive && liveBootSec && (
                      <div
                        style={{
                          fontFamily: 'var(--font-mono)',
                          fontSize: 10,
                          color: 'var(--ink-secondary)',
                        }}
                      >
                        本次实机冷启动：{liveBootSec}s
                      </div>
                    )}
                    {live && 'writeTicks' in live && live.writeTicks !== undefined && (
                      <div
                        style={{
                          fontFamily: 'var(--font-mono)',
                          fontSize: 10,
                          color: 'var(--braun-orange)',
                          fontWeight: 700,
                        }}
                      >
                        ● 实机本次：{(live.wallMs / 1000).toFixed(2)}s ({live.writeTicks}t / {live.readTicks}t)
                      </div>
                    )}
                  </div>
                );
              };

              return (
                <div key={row.id} className="bench-row">
                  <div>
                    <div style={{ fontWeight: 600, fontSize: 12 }}>{row.label}</div>
                    <div style={{ fontSize: 10.5, color: 'var(--ink-muted)' }}>
                      {row.spec}
                    </div>
                  </div>
                  {renderSide(
                    'riscv',
                    row.rv64MonoSec,
                    row.rv64MicroSec,
                    row.rv64Speedup,
                    row.rv64Ticks,
                    rvLive
                  )}
                  {renderSide(
                    'loongarch',
                    row.la64MonoSec,
                    row.la64MicroSec,
                    row.la64Speedup,
                    row.la64Ticks,
                    laLive
                  )}
                </div>
              );
            })}
          </div>
        </div>

        {/* Bottom 4 Microkernel Core Invariants */}
        <div>
          <div
            style={{
              fontSize: 12,
              fontWeight: 700,
              marginBottom: 7,
              color: 'var(--ink)',
            }}
          >
            微内核核心不变量一键实机验真（4 项真实内核/用户态自测套件）
          </div>
          <div className="invariant-grid">
            {INVARIANT_TESTS.map((spec) => {
              // Cache invariant results per arch so switching RV64 <-> LA64 preserves runs.
              const res = invariantResults[`${arch}:${spec.id}`];
              const isRunning = runningInvariant === spec.id;
              return (
                <div
                  key={spec.id}
                  className={`invariant-chip ${
                    res ? (res.passed ? 'passed' : 'failed') : ''
                  }`}
                >
                  <div
                    style={{
                      display: 'flex',
                      alignItems: 'center',
                      justifyContent: 'space-between',
                      gap: 6,
                    }}
                  >
                    <span
                      style={{
                        fontFamily: 'var(--font-mono)',
                        fontWeight: 700,
                        fontSize: 12,
                      }}
                    >
                      {spec.title}
                    </span>
                    <div style={{ display: 'flex', alignItems: 'center', gap: 5 }}>
                      {res && (
                        <span
                          className={`status-pill ${
                            res.passed ? 'protected' : 'fused'
                          }`}
                        >
                          {res.passed ? 'PASS' : 'FAIL'} · {(res.wallMs / 1000).toFixed(1)}s
                        </span>
                      )}
                      <button
                        type="button"
                        className="chip-btn primary"
                        disabled={!ready || busy}
                        onClick={() => void onRunInvariant(spec.id)}
                      >
                        {isRunning ? '执行中...' : `实机运行 (${spec.refDuration})`}
                      </button>
                    </div>
                  </div>
                  <div style={{ fontSize: 11, color: 'var(--ink-secondary)' }}>
                    {spec.description}
                  </div>
                  {res && (
                    <div
                      style={{
                        fontFamily: 'var(--font-mono)',
                        fontSize: 10.5,
                        color: res.passed ? 'var(--emerald)' : 'var(--danger)',
                        display: 'flex',
                        justifyContent: 'space-between',
                        alignItems: 'center',
                      }}
                    >
                      <span>{res.summary}</span>
                      <button
                        type="button"
                        className="chip-btn"
                        style={{ padding: '1px 6px', fontSize: 10 }}
                        onClick={() =>
                          setExpandedRaw(expandedRaw === spec.id ? null : spec.id)
                        }
                      >
                        {expandedRaw === spec.id ? '收起日志' : '查看输出'}
                      </button>
                    </div>
                  )}
                  {res && expandedRaw === spec.id && (
                    <pre
                      style={{
                        margin: 0,
                        padding: 8,
                        background: '#1a1a18',
                        color: '#e7e5df',
                        borderRadius: 6,
                        fontFamily: 'var(--font-mono)',
                        fontSize: 10.5,
                        maxHeight: 140,
                        overflow: 'auto',
                        whiteSpace: 'pre-wrap',
                      }}
                    >
                      {res.raw}
                    </pre>
                  )}
                </div>
              );
            })}
          </div>
        </div>
      </div>
    </>
  );
}
