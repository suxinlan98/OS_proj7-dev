// SPDX-License-Identifier: BSD-2-Clause
// Selected node diagnostic deck supporting all 12 topology nodes:
// 10 core resident processes (init + 9 services), userland Shell (sh), and pure microkernel TCB.
// Combines live fault-recovery telemetry with static init.c least-privilege capability contracts.

import { useEffect, useState } from 'react';
import {
  ARCH_PROFILES,
  formatKib,
  formatSignedPct,
  NODE_CAPABILITY_CONTRACTS,
  SERVICE_CATALOG,
  type CapRight,
  type SourceLink,
} from '../../shared/catalog';
import type {
  Arch,
  KernelMetrics,
  SelectableNodeId,
  ServiceId,
  SessionSnapshot,
} from '../../shared/protocol';

interface NodeDeckProps {
  arch: Arch;
  selectedNode: SelectableNodeId;
  snapshot: SessionSnapshot | null;
  kernelMetrics: KernelMetrics | null;
  activeStepIndex: number | null;
  busy: boolean;
  ready: boolean;
  hasFusedService: boolean;
  avalancheRunning: boolean;
  onKill: (target: ServiceId | 'sh') => void;
  onCrashLoop: (svc: ServiceId) => void;
  onAvalanche: () => void;
  onReset: () => void;
  onRunKernelGuardCheck: () => void;
  onOpenSource: () => void;
  onOpenTopoSource: () => void;
  onOpenCustomSource: (title: string, links: SourceLink[]) => void;
  onSelectNode: (node: SelectableNodeId) => void;
}

type DeckTab = 'recovery' | 'contract';

function capRightClass(right: CapRight): string {
  switch (right) {
    case 'CAP_R':
      return 'r';
    case 'CAP_W':
      return 'w';
    case 'CAP_N':
      return 'n';
    case 'CAP_GRANT_R':
    case 'CAP_GRANT_W':
      return 'g';
  }
}

export function NodeDeck({
  arch,
  selectedNode,
  snapshot,
  kernelMetrics,
  activeStepIndex,
  busy,
  ready,
  hasFusedService,
  avalancheRunning,
  onKill,
  onCrashLoop,
  onAvalanche,
  onReset,
  onRunKernelGuardCheck,
  onOpenSource,
  onOpenTopoSource,
  onOpenCustomSource,
  onSelectNode,
}: NodeDeckProps) {
  const [confirmFuseFor, setConfirmFuseFor] = useState<ServiceId | null>(null);
  const [deckTab, setDeckTab] = useState<DeckTab>('recovery');

  useEffect(() => {
    setConfirmFuseFor(null);
  }, [selectedNode]);

  const contract = NODE_CAPABILITY_CONTRACTS[selectedNode];
  const profile = ARCH_PROFILES[arch];

  // Normalize kernel, sh, and supervised services into one display identity.
  // Live runtime identity (PID + generation / restart count) for the selected node
  const isService = selectedNode !== 'sh' && selectedNode !== 'kernel';
  const serviceState = isService ? snapshot?.services[selectedNode] : undefined;
  const isFused = serviceState?.status === 'fused';

  const livePid: number | null =
    selectedNode === 'sh'
      ? (snapshot?.shPid ?? null)
      : selectedNode === 'kernel'
        ? null
        : (serviceState?.pid ?? null);
  const livePrevPid: number | null =
    selectedNode === 'sh'
      ? (snapshot?.shPrevPid ?? null)
      : isService
        ? (serviceState?.prevPid ?? null)
        : null;
  const liveRestarts: number =
    selectedNode === 'sh'
      ? (snapshot?.shRestartCount ?? 0)
      : isService
        ? (serviceState?.restartCount ?? 0)
        : 0;
  const liveGen = liveRestarts + 1;
  const liveProcState =
    selectedNode === 'kernel'
      ? 'S-Mode / PLV0'
      : selectedNode === 'sh'
        ? (snapshot?.shPid ? 'alive' : 'restarting')
        : (serviceState?.procState ?? 'boot');

  // Suppress premature Gen 1 badges until the initial PID probe completes.
  const isBootingNode =
    !snapshot ||
    (isService && serviceState?.status === 'booting') ||
    (selectedNode === 'sh' && snapshot.shPid === null && !snapshot.shVerified);

  const genPill =
    selectedNode === 'kernel' ? (
      <span className="gen-pill">常驻内核态</span>
    ) : selectedNode === 'init' ? (
      <span className="gen-pill">PID 1 · 常驻根进程 (Gen 1)</span>
    ) : selectedNode === 'procd' ? (
      <span className="gen-pill">用户态 TCB · 防杀常驻 (Gen 1)</span>
    ) : isBootingNode ? (
      <span className="gen-pill">代次采集中…</span>
    ) : (
      <span
        className={`gen-pill ${liveRestarts > 0 ? 'bumped' : ''}`}
        title={contract.generationNote}
      >
        Gen {liveGen}
        {liveRestarts > 0 ? ` · 重启×${liveRestarts}` : ' · 初始'}
      </span>
    );

  const tabSwitcher = (
    <div className="deck-subtabs" role="tablist" aria-label="节点诊断与最小权限切换">
      <button
        type="button"
        role="tab"
        aria-selected={deckTab === 'recovery'}
        className={`deck-subtab ${deckTab === 'recovery' ? 'active' : ''}`}
        onClick={() => setDeckTab('recovery')}
      >
        故障自愈
      </button>
      <button
        type="button"
        role="tab"
        aria-selected={deckTab === 'contract'}
        className={`deck-subtab ${deckTab === 'contract' ? 'active' : ''}`}
        onClick={() => setDeckTab('contract')}
      >
        能力与权限契约
      </button>
    </div>
  );

  const avalancheBtn = (
    <button
      type="button"
      className="btn-avalanche"
      disabled={!ready || busy || hasFusedService}
      onClick={() => {
        setConfirmFuseFor(null);
        onAvalanche();
      }}
      title={
        hasFusedService
          ? '存在已熔断服务，请先点击 RESET 恢复 8/8 可重启服务后再演示全员雪崩自愈'
          : '一条 kill 命令同时强杀全部 8 个可重启守护服务（仅留内核、PID 1 init 与 procd TCB），验证 init 自动全员拉起'
      }
    >
      <span>{avalancheRunning ? '⏳' : '⚡'}</span>
      <span>{avalancheRunning ? '8 服务雪崩重建中...' : '全服务雪崩自愈 (8 服务)'}</span>
    </button>
  );

  const renderCapSummaryStrip = () => {
    const mmioText = contract.hwGrants.mmio(arch);
    const hasHw =
      selectedNode === 'virtio_diskd' ||
      selectedNode === 'uartd' ||
      selectedNode === 'timerd' ||
      selectedNode === 'procd' ||
      selectedNode === 'kernel' ||
      selectedNode === 'init';
    return (
      <div className="cap-summary-strip">
        <div className="cap-summary-items">
          <span className="cap-summary-label">最小权限契约:</span>
          {contract.caps.map((c) => {
            // Optional secondary FS slots (ext2d/fat32d) dim once their endpoint is fused.
            const isOptFused =
              c.optional &&
              ((c.capName === 'ext2d' && snapshot?.services.ext2d.status === 'fused') ||
                (c.capName === 'fat32d' && snapshot?.services.fat32d.status === 'fused'));
            return (
              <span
                key={`${c.capName}-${c.targetEndpoint}`}
                className={`cap-mini-pill ${isOptFused ? 'omitted' : ''}`}
                title={`${c.capName} → ${c.targetEndpoint} (${c.rights.join('|')}) · Badge: ${c.badgeRule}`}
              >
                <strong>{c.capName}</strong>
                <span>:{c.rights.map((r) => r.replace('CAP_', '')).join('|')}</span>
                {c.dynamicEpoch && <em> ep#{liveGen}</em>}
                {!c.dynamicEpoch && c.badgeRule.startsWith('BLK_SLICE_BADGE') && (
                  <em> [64b Slice]</em>
                )}
                {!c.dynamicEpoch && c.badgeRule.startsWith('VFS_BADGE_PM') && (
                  <em> [PM]</em>
                )}
              </span>
            );
          })}
          <span className={`cap-hw-pill ${hasHw ? 'privileged' : 'zero'}`}>
            {selectedNode === 'timerd'
              ? 'SYSCALL_MASK_TIMER'
              : selectedNode === 'procd'
                ? 'SYSCALL_MASK_TASK | PM'
                : hasHw
                  ? mmioText.split('（')[0]
                  : '0 MMIO · 0 IRQ · 0 DMA'}
          </span>
        </div>
        <button
          type="button"
          className="cap-expand-link"
          onClick={() => setDeckTab('contract')}
        >
          完整契约 →
        </button>
      </div>
    );
  };

  const renderContractPanel = (actionsSlot: React.ReactNode) => {
    const initLink = contract.initSource(arch);
    return (
      <div className="deck-contract-body">
        {/* Col 1: Static init.c capability injection table */}
        <div className="contract-card">
          <div className="contract-card-head">
            <span className="contract-card-title">
              静态能力契约 · <code>{contract.initFunction}</code>
            </span>
            <button
              type="button"
              className="chip-btn"
              style={{ padding: '1px 7px', fontSize: 10.5 }}
              onClick={() =>
                onOpenCustomSource(`${selectedNode} · init.c 最小权限分配源码`, [initLink])
              }
            >
              &lt;/&gt; 定位 init.c
            </button>
          </div>
          <div className="contract-cap-list">
            {contract.caps.map((entry) => {
              const optOmitted =
                entry.optional &&
                ((entry.capName === 'ext2d' && snapshot?.services.ext2d.status === 'fused') ||
                  (entry.capName === 'fat32d' && snapshot?.services.fat32d.status === 'fused'));
              return (
                <div
                  key={`${entry.capName}-${entry.targetEndpoint}`}
                  className={`contract-cap-row ${optOmitted ? 'omitted' : ''}`}
                >
                  <div className="contract-cap-left">
                    <code className="cap-name-code">{entry.capName}</code>
                    <span className="cap-ep-arrow">→</span>
                    <span className="cap-target">{entry.targetEndpoint}</span>
                    {optOmitted && (
                      <span
                        className="cap-omitted-tag"
                        title="对端端点已关闭（调用即返回 EIPC_DEAD）；vfsd 下次重启时 init 将省略该能力槽"
                      >
                        端点已熔断
                      </span>
                    )}
                  </div>
                  <div className="contract-cap-right">
                    {entry.rights.map((r) => (
                      <span key={r} className={`cap-right-chip ${capRightClass(r)}`}>
                        {r}
                      </span>
                    ))}
                    <span className="cap-badge-text" title={entry.note}>
                      {entry.dynamicEpoch
                        ? `Badge: vfs_client_epoch ≈ #${liveGen}`
                        : `Badge: ${entry.badgeRule}`}
                    </span>
                  </div>
                </div>
              );
            })}
          </div>
        </div>

        {/* Col 2: Live runtime state + hardware authority + denials */}
        <div className="contract-card">
          <div className="contract-card-head">
            <span className="contract-card-title">
              运行态身份与硬件隔离边界 · <code>{contract.tierText}</code>
            </span>
          </div>
          <div className="contract-runtime-bar">
            <span>
              当前 PID: <strong>{livePid !== null ? `#${livePid}` : selectedNode === 'kernel' ? 'TCB' : isFused ? '已关闭' : '…'}</strong>
            </span>
            <span>
              上一代: <strong>{livePrevPid !== null ? `#${livePrevPid}` : '—'}</strong>
            </span>
            <span>
              代次: <strong>{selectedNode === 'kernel' ? '常驻' : `Gen ${liveGen} (重启 ${liveRestarts})`}</strong>
            </span>
            <span>
              状态: <strong>{liveProcState}</strong>
            </span>
          </div>
          <div className="contract-hw-grid">
            <div>
              <span className="hw-k">MMIO</span>
              <span className="hw-v">{contract.hwGrants.mmio(arch)}</span>
            </div>
            <div>
              <span className="hw-k">IRQ</span>
              <span className="hw-v">{contract.hwGrants.irq(arch)}</span>
            </div>
            <div>
              <span className="hw-k">DMA</span>
              <span className="hw-v">{contract.hwGrants.dma}</span>
            </div>
            {contract.hwGrants.kernelHooks && (
              <div>
                <span className="hw-k">内核钩子</span>
                <span className="hw-v">
                  {selectedNode === 'kernel' && kernelMetrics?.elf[arch]?.available
                    ? `零文件系统/块/终端策略代码（实检 ${kernelMetrics.elf[arch].symbolGate.definedSymbols} 符号，${kernelMetrics.elf[arch].symbolGate.rulesChecked}/${kernelMetrics.elf[arch].symbolGate.rulesTotal} 门禁 ${kernelMetrics.elf[arch].symbolGate.violations.length} 违规）`
                    : contract.hwGrants.kernelHooks}
                </span>
              </div>
            )}
          </div>
          <div className="contract-denials">
            {contract.denials.map((d) => (
              <div key={d} className="contract-denial-item">
                <span className="denial-x">✕</span>
                <span>{d}</span>
              </div>
            ))}
          </div>
        </div>

        {/* Col 3: Keep live actions always accessible */}
        {actionsSlot}
      </div>
    );
  };

  // ====== Special Deck 1: Userland Shell (sh) ======
  if (selectedNode === 'sh') {
    const shPid = snapshot?.shPid ?? null;
    const shVerified = Boolean(snapshot?.shVerified);
    const shPrevPid = snapshot?.shPrevPid ?? null;
    const shRecoveryMs = snapshot?.shRecoveryMs ?? null;
    const steps = ['kill sh', 'init 回收僵尸', '剥离主控端点', '拉起新 sh'];

    const shActions = (
      <div className="deck-actions">
        <button
          type="button"
          className="btn-kill"
          disabled={!ready || busy || shPid === null}
          onClick={() => onKill('sh')}
        >
          <span>⚡</span>
          <span>强制终止 kill {shPid ?? '?'}</span>
        </button>
        <button
          type="button"
          className="btn-fuse"
          disabled
          title="sh 不是常驻微内核服务，退出后由 init 节流重启，不受 5 秒熔断端点关闭约束"
        >
          非守护服务 (无熔断)
        </button>
      </div>
    );

    return (
      <div className="node-deck">
        <div className="deck-top">
          <div className="deck-selected-group">
            <span className="deck-selected-label">SELECTED: sh</span>
            {shVerified && shPrevPid && shPid ? (
              <span className="status-pill verified">
                PID {shPrevPid} → {shPid}
                {shRecoveryMs !== null ? ` · ${shRecoveryMs} ms` : ''}
              </span>
            ) : (
              <span className="status-pill">PID {shPid ?? '?'}</span>
            )}
            {genPill}
            {tabSwitcher}
            <button type="button" className="btn-outline-sm" onClick={onOpenSource}>
              <span style={{ fontFamily: 'var(--font-mono)', fontWeight: 700 }}>&lt;/&gt;</span>
              源码
            </button>
          </div>
          {avalancheBtn}
        </div>

        {deckTab === 'contract' ? (
          renderContractPanel(shActions)
        ) : (
          <>
            <div className="deck-body">
              <div className="diag-card">
                <div className="diag-label">能否恢复</div>
                <div className="diag-value">
                  <span className="dot ok" />
                  <span>init 自动拉起新交互 Shell</span>
                </div>
              </div>
              <div className="diag-card">
                <div className="diag-label">IPC 与隔离边界</div>
                <div className="diag-value mono">4 枚最小 CAP_W · Tier 0</div>
              </div>
              <div className="diag-card">
                <div className="diag-label">能力剥离门禁</div>
                <div className="diag-value mono">proc_fork_cfg(FORK_CLEAN_CAPS)</div>
              </div>
              <div className="diag-card">
                <div className="diag-label">如何恢复（实时步骤）</div>
                <div className="steps-chain">
                  {steps.map((s, idx) => (
                    <span key={s} style={{ display: 'inline-flex', alignItems: 'center', gap: 3 }}>
                      <span className={`step-chip ${shVerified ? 'done' : ''}`}>{s}</span>
                      {idx < steps.length - 1 && <span className="step-arrow">→</span>}
                    </span>
                  ))}
                </div>
              </div>
              {shActions}
            </div>
            {renderCapSummaryStrip()}
          </>
        )}
      </div>
    );
  }

  // ====== Special Deck 2: Pure Microkernel TCB (kernel) ======
  if (selectedNode === 'kernel') {
    const archElf = kernelMetrics?.elf[arch] ?? null;
    const srcMetrics = kernelMetrics?.source ?? null;
    const violations = archElf?.symbolGate.violations.length ?? 0;
    const symUnchecked = Boolean(
      archElf?.available && archElf.symbolGate.rulesChecked < archElf.symbolGate.rulesTotal
    );
    const kernelStatusPill = !kernelMetrics ? (
      <span className="status-pill">实读 ELF / LOC…</span>
    ) : archElf?.available && archElf.textBytes !== null ? (
      <span
        className={`status-pill ${violations > 0 ? 'fused' : symUnchecked ? '' : 'protected'}`}
        title={`实读 ${archElf.elfPath}：.text ${archElf.textBytes.toLocaleString('en-US')} B (${formatSignedPct(archElf.deltaPct ?? 0)}) · 实检 ${archElf.symbolGate.definedSymbols} 符号 (${violations} 违规) · 纯内核源码 ${srcMetrics?.lines.toLocaleString('en-US')} LOC (${srcMetrics?.files} 文件)`}
      >
        .text {formatKib(archElf.textBytes)} · {srcMetrics?.lines.toLocaleString('en-US')} LOC
        {violations > 0 ? ` · ${violations} 违规` : symUnchecked ? ' · 无 .symtab' : ''}
      </span>
    ) : (
      <span className="status-pill" title={archElf?.error}>
        ELF 未构建 · {srcMetrics?.lines.toLocaleString('en-US') ?? '—'} LOC
      </span>
    );

    const kernelActions = (
      <div className="deck-actions">
        <button
          type="button"
          className="btn-kill"
          disabled={!ready || busy}
          onClick={onRunKernelGuardCheck}
          title="在实机运行 dvmmaptest + pmemtest 验证普通用户进程越权访问 MMIO / DMA 被内核拒绝"
        >
          <span>🛡</span>
          <span>MMIO/DMA 越权验真</span>
        </button>
        <button type="button" className="btn-fuse" onClick={onOpenTopoSource}>
          查看 EIPC_TOPO 源码
        </button>
      </div>
    );

    return (
      <div className="node-deck">
        <div className="deck-top">
          <div className="deck-selected-group">
            <span className="deck-selected-label">
              SELECTED: 内核 TCB ({profile.shortLabel})
            </span>
            {kernelStatusPill}
            {genPill}
            {tabSwitcher}
            <button type="button" className="btn-outline-sm" onClick={onOpenSource}>
              <span style={{ fontFamily: 'var(--font-mono)', fontWeight: 700 }}>&lt;/&gt;</span>
              源码
            </button>
          </div>
          {avalancheBtn}
        </div>

        {deckTab === 'contract' ? (
          renderContractPanel(kernelActions)
        ) : (
          <>
            <div className="deck-body">
              <div className="diag-card">
                <div className="diag-label">虚存与内存配置</div>
                <div className="diag-value mono">
                  {profile.mmu} · {profile.memory}
                </div>
              </div>
              <div className="diag-card">
                <div className="diag-label">外设总线与中断</div>
                <div className="diag-value mono">
                  {profile.blkBus} · {profile.irqCtrl}
                </div>
              </div>
              <div className="diag-card">
                <div className="diag-label">硬件 DMA 静默门禁</div>
                <div className="diag-value mono">{profile.dmaQuiesceShort}</div>
              </div>
              <div className="diag-card">
                <div className="diag-label">纯机制特权边界</div>
                <div className="steps-chain">
                  <span className="step-chip done">EIPC_TOPO 防死锁</span>
                  <span className="step-arrow">·</span>
                  <span className="step-chip done">默认拒绝 IRQ</span>
                  <span className="step-arrow">·</span>
                  <span className="step-chip done">dev_map/dev_ctl/pmem 鉴权</span>
                </div>
              </div>
              {kernelActions}
            </div>
            {renderCapSummaryStrip()}
          </>
        )}
      </div>
    );
  }

  // ====== Core 10 Resident Processes Deck (init + 9 services) ======
  const selectedService: ServiceId = selectedNode;
  const meta = SERVICE_CATALOG[selectedService];
  const pid = serviceState?.pid ?? null;
  const isProtectedTcb = selectedService === 'init' || selectedService === 'procd';

  const statusPill = () => {
    if (!serviceState || serviceState.status === 'booting') {
      return <span className="status-pill">正在启动采集 PID...</span>;
    }
    if (serviceState.status === 'fused') {
      return <span className="status-pill fused">已熔断 · 端点已关闭</span>;
    }
    if (isProtectedTcb) {
      if (serviceState.verified) {
        return (
          <span className="status-pill protected">
            {selectedService === 'init' ? 'PID 1 防杀验证通过' : `PID ${pid ?? '?'} TCB 防杀通过`}
          </span>
        );
      }
      return <span className="status-pill">PID {pid ?? '?'} · 防杀 TCB</span>;
    }
    if (serviceState.verified && serviceState.prevPid !== null && pid !== null) {
      const ms = serviceState.lastRecoveryMs;
      return (
        <span className="status-pill verified">
          PID {serviceState.prevPid} → {pid}
          {ms !== null ? ` · ${ms} ms` : ''}
        </span>
      );
    }
    return <span className="status-pill">PID {pid ?? '?'}</span>;
  };

  // Gate crash-loop fusing on non-leaf daemons behind an inline warning banner.
  const handleFuseClick = () => {
    if (isProtectedTcb) return;
    if (!meta.crashLoopSafe) {
      setConfirmFuseFor(selectedService);
      return;
    }
    setConfirmFuseFor(null);
    onCrashLoop(selectedService);
  };

  const serviceActions = (
    <div className="deck-actions">
      {isFused ? (
        <button
          type="button"
          className="btn-reset-fuse"
          disabled={busy}
          onClick={() => {
            setConfirmFuseFor(null);
            onReset();
          }}
          title="端点已被 init 永久关闭，点击冷重启干净副本恢复该服务"
        >
          <span>↺</span>
          <span>已熔断 · 点击 RESET</span>
        </button>
      ) : (
        <button
          type="button"
          className="btn-kill"
          disabled={!ready || busy || pid === null}
          onClick={() => {
            setConfirmFuseFor(null);
            onKill(selectedService);
          }}
        >
          <span>⚡</span>
          <span>
            {isProtectedTcb
              ? `尝试终止 kill ${pid ?? '?'}`
              : `强制终止 kill ${pid ?? '?'}`}
          </span>
        </button>
      )}
      <button
        type="button"
        className="btn-fuse"
        disabled={!ready || busy || isFused || isProtectedTcb || pid === null}
        onClick={handleFuseClick}
        title={
          isFused
            ? '已触发 5 秒窗崩溃循环熔断'
            : isProtectedTcb
              ? `${selectedService} 受内核 kkill() TCB 防杀保护，无法连杀熔断`
              : '5秒内连续崩溃超过5次触发 init 崩溃循环熔断'
        }
      >
        {isFused
          ? '已触发崩溃循环熔断'
          : isProtectedTcb
            ? '防杀 TCB (无熔断)'
            : '连杀测试崩溃熔断'}
      </button>
    </div>
  );

  return (
    <div className="node-deck">
      <div className="deck-top">
        <div className="deck-selected-group">
          <span className="deck-selected-label">SELECTED: {meta.displayName}</span>
          {statusPill()}
          {genPill}
          {tabSwitcher}
          <button type="button" className="btn-outline-sm" onClick={onOpenSource}>
            <span style={{ fontFamily: 'var(--font-mono)', fontWeight: 700 }}>&lt;/&gt;</span>
            源码
          </button>
        </div>
        {avalancheBtn}
      </div>

      {confirmFuseFor === selectedService && meta.crashLoopWarning && (
        <div className="fuse-warning-banner">
          <span>
            <strong>熔断安全提示：</strong>
            {meta.crashLoopWarning}
          </span>
          <div className="fuse-warning-actions">
            <button
              type="button"
              className="chip-btn primary"
              onClick={() => {
                setConfirmFuseFor(null);
                onSelectNode('ext2d');
              }}
            >
              切到 ext2d 体验
            </button>
            <button
              type="button"
              className="chip-btn danger"
              disabled={!ready || busy || isFused}
              onClick={() => {
                setConfirmFuseFor(null);
                onCrashLoop(selectedService);
              }}
            >
              仍要熔断 {meta.displayName}
            </button>
            <button
              type="button"
              className="chip-btn"
              onClick={() => setConfirmFuseFor(null)}
            >
              取消
            </button>
          </div>
        </div>
      )}

      {deckTab === 'contract' ? (
        renderContractPanel(serviceActions)
      ) : (
        <>
          <div className="deck-body">
            <div className="diag-card">
              <div className="diag-label">能否恢复</div>
              <div className="diag-value" title={meta.canRecoverLabel}>
                <span className={`dot ${isFused ? 'fused' : meta.canRecoverTone}`} />
                <span>{isFused ? '已触发熔断 (需 RESET)' : meta.canRecoverLabel}</span>
              </div>
            </div>

            <div className="diag-card">
              <div className="diag-label">IPC 与隔离边界</div>
              <div className="diag-value mono" title={meta.ipcBoundary}>
                {meta.ipcBoundary}
              </div>
            </div>

            <div className="diag-card">
              <div className="diag-label">{meta.gateTitle}</div>
              <div className="diag-value mono" title={meta.gateText(arch)}>
                {meta.gateText(arch)}
              </div>
            </div>

            <div className="diag-card">
              <div className="diag-label">
                {isFused ? '熔断状态说明' : '如何恢复（实时步骤）'}
              </div>
              {isFused ? (
                <div className="steps-chain" style={{ color: 'var(--danger)' }}>
                  <span className="step-chip fused-chip">5s 内连崩 &gt;5 次</span>
                  <span className="step-arrow">→</span>
                  <span className="step-chip fused-chip">init 关闭端点隔离</span>
                  <span className="step-arrow">→</span>
                  <span className="step-chip done">其余服务正常</span>
                </div>
              ) : (
                <div className="steps-chain">
                  {meta.recoverySteps.map((step, idx) => {
                    // Highlight live recovery stage while running; mark all steps done once verified.
                    const cls =
                      activeStepIndex === null
                        ? serviceState?.verified
                          ? 'done'
                          : ''
                        : idx < activeStepIndex
                          ? 'done'
                          : idx === activeStepIndex
                            ? 'active'
                            : '';
                    return (
                      <span
                        key={step}
                        style={{ display: 'inline-flex', alignItems: 'center', gap: 3 }}
                      >
                        <span className={`step-chip ${cls}`}>{step}</span>
                        {idx < meta.recoverySteps.length - 1 && (
                          <span className="step-arrow">→</span>
                        )}
                      </span>
                    );
                  })}
                </div>
              )}
            </div>

            {serviceActions}
          </div>
          {renderCapSummaryStrip()}
        </>
      )}
    </div>
  );
}
