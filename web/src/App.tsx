// SPDX-License-Identifier: BSD-2-Clause
// Main HN-xv6 Dual-Arch Microkernel Web Console Application.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ARCH_PROFILES,
  formatKib,
  formatSignedPct,
  KERNEL_SOURCES,
  SERVICE_CATALOG,
  SH_SOURCES,
  TOPO_SOURCE_LINK,
  type SourceLink,
} from '../shared/catalog';
import type {
  Arch,
  BenchResult,
  InvariantResult,
  InvariantTestId,
  IpcLabCaseId,
  IpcLabCaseResult,
  KernelMetrics,
  PulseEvent,
  SelectableNodeId,
  ServerWsMessage,
  ServiceId,
  SessionSnapshot,
  VolumeId,
} from '../shared/protocol';
import { BenchmarkView } from './components/BenchmarkView';
import { GuidedTourBar, GuidedTourCard } from './components/GuidedTour';
import { IpcLabView } from './components/IpcLabView';
import { NodeDeck } from './components/NodeDeck';
import { SourceDrawer } from './components/SourceDrawer';
import {
  TerminalPane,
  type TerminalPaneHandle,
} from './components/TerminalPane';
import { TopologyGraph } from './components/TopologyGraph';
import { VolumeExplorer } from './components/VolumeExplorer';
import { connectConsoleWs, consoleApi } from './lib/api';
import {
  executeGuideStepAction,
  GUIDE_STEPS,
  type GuideActionOutcome,
} from './scenarios/guide';

export type ActiveTab = 'topology' | 'volumes' | 'benchmark' | 'ipc_lab';

interface ToastState {
  level: 'info' | 'success' | 'warn' | 'error';
  text: string;
}

export function App() {
  const [activeTab, setActiveTab] = useState<ActiveTab>('topology');
  const [snapshot, setSnapshot] = useState<SessionSnapshot | null>(null);
  const [kernelMetrics, setKernelMetrics] = useState<KernelMetrics | null>(null);
  const [refreshingMetrics, setRefreshingMetrics] = useState(false);
  const [wsConnected, setWsConnected] = useState(false);
  const [selectedNode, setSelectedNode] =
    useState<SelectableNodeId>('virtio_diskd');
  const [pulses, setPulses] = useState<PulseEvent[]>([]);
  const [latestRelayPulse, setLatestRelayPulse] = useState<PulseEvent | null>(null);
  const [latestRelayReceivedAt, setLatestRelayReceivedAt] = useState<number | null>(null);
  const [recoverySteps, setRecoverySteps] = useState<
    Partial<Record<ServiceId, number>>
  >({});
  const [sourceDrawerOpen, setSourceDrawerOpen] = useState(false);
  const [sourceDrawerMode, setSourceDrawerMode] = useState<'node' | 'topo' | 'custom'>(
    'node'
  );
  const [customSourceSpec, setCustomSourceSpec] = useState<{
    title: string;
    links: SourceLink[];
  } | null>(null);
  const [toast, setToast] = useState<ToastState | null>(null);
  const [liveBench, setLiveBench] = useState<
    Partial<Record<`${Arch}:${VolumeId}`, BenchResult>>
  >({});
  const [invariantResults, setInvariantResults] = useState<
    Partial<Record<`${Arch}:${InvariantTestId}`, InvariantResult>>
  >({});
  const [runningInvariant, setRunningInvariant] =
    useState<InvariantTestId | null>(null);
  const [ipcLabResults, setIpcLabResults] = useState<
    Partial<Record<`${Arch}:${IpcLabCaseId}`, IpcLabCaseResult>>
  >({});
  const [runningIpcLab, setRunningIpcLab] = useState<IpcLabCaseId | 'all' | null>(null);
  const [avalancheRunning, setAvalancheRunning] = useState(false);
  const [guideOpen, setGuideOpen] = useState(false);
  const [guideStepIdx, setGuideStepIdx] = useState(0);
  const [guideOutcomes, setGuideOutcomes] = useState<
    Partial<Record<`${Arch}:${string}`, GuideActionOutcome>>
  >({});
  const [runningGuideStepId, setRunningGuideStepId] = useState<string | null>(null);

  const termRef = useRef<TerminalPaneHandle | null>(null);
  const wsRef = useRef<ReturnType<typeof connectConsoleWs> | null>(null);
  const toastTimerRef = useRef<number | null>(null);
  const stepClearTimersRef = useRef<Partial<Record<ServiceId, number>>>({});
  const runningInvariantRef = useRef<InvariantTestId | null>(null);
  runningInvariantRef.current = runningInvariant;
  const avalancheRunningRef = useRef(false);
  avalancheRunningRef.current = avalancheRunning;
  const runningGuideStepIdRef = useRef<string | null>(null);
  runningGuideStepIdRef.current = runningGuideStepId;

  const clearAllStepTimers = useCallback(() => {
    for (const timer of Object.values(stepClearTimersRef.current)) {
      if (timer !== undefined) window.clearTimeout(timer);
    }
    stepClearTimersRef.current = {};
  }, []);

  const showToast = useCallback(
    (level: ToastState['level'], text: string) => {
      setToast({ level, text });
      if (toastTimerRef.current !== null) {
        window.clearTimeout(toastTimerRef.current);
      }
      toastTimerRef.current = window.setTimeout(() => setToast(null), 4200);
    },
    []
  );

  const pushPulse = useCallback((pulse: PulseEvent) => {
    if (pulse.hops && pulse.hops.length > 0) {
      setLatestRelayPulse(pulse);
      setLatestRelayReceivedAt(Date.now());
      return;
    }
    setPulses((prev) => [...prev.slice(-8), pulse]);
    window.setTimeout(() => {
      setPulses((prev) => prev.filter((p) => p.id !== pulse.id));
    }, 560);
  }, []);

  useEffect(() => {
    const conn = connectConsoleWs(
      (msg: ServerWsMessage) => {
        switch (msg.type) {
          case 'snapshot':
            setSnapshot(msg.snapshot);
            break;
          case 'metrics':
            setKernelMetrics(msg.metrics);
            break;
          case 'terminal':
            termRef.current?.write(msg.data);
            break;
          case 'terminal_history':
            // Replace existing buffer on initial connect / WS reconnect so scrollback never duplicates
            termRef.current?.reset();
            termRef.current?.write(msg.data);
            break;
          case 'terminal_reset':
            clearAllStepTimers();
            setRecoverySteps({});
            setLatestRelayPulse(null);
            setLatestRelayReceivedAt(null);
            termRef.current?.reset(
              `# [HN-xv6] 启动干净隔离副本 (${
                msg.arch === 'riscv' ? 'RV64' : 'LA64'
              } · ${msg.reason})...`
            );
            break;
          case 'pulse':
            pushPulse(msg.pulse);
            break;
          case 'recovery_step': {
            const prevTimer = stepClearTimersRef.current[msg.service];
            if (prevTimer !== undefined) {
              window.clearTimeout(prevTimer);
              delete stepClearTimersRef.current[msg.service];
            }
            setRecoverySteps((prev) => ({
              ...prev,
              [msg.service]: msg.stepIndex,
            }));
            // Once the final recovery step fires, hold orange briefly for visual
            // feedback and then settle so all steps turn emerald `.done`.
            if (msg.stepIndex >= msg.totalSteps - 1) {
              stepClearTimersRef.current[msg.service] = window.setTimeout(() => {
                delete stepClearTimersRef.current[msg.service];
                setRecoverySteps((prev) => {
                  const next = { ...prev };
                  delete next[msg.service];
                  return next;
                });
              }, 350);
            }
            break;
          }
          case 'service_event':
            if (msg.event === 'fused' && msg.service !== 'sh') {
              const svc = msg.service;
              const prevTimer = stepClearTimersRef.current[svc];
              if (prevTimer !== undefined) {
                window.clearTimeout(prevTimer);
                delete stepClearTimersRef.current[svc];
              }
              setRecoverySteps((prev) => {
                const next = { ...prev };
                delete next[svc];
                return next;
              });
            }
            // Avoid spamming toasts during svcrecovertest / fscktest / full avalanche / guided step
            if (
              runningInvariantRef.current !== null ||
              avalancheRunningRef.current ||
              runningGuideStepIdRef.current !== null
            ) {
              break;
            }
            if (msg.event === 'restarted') {
              showToast(
                'success',
                `${msg.service} 自愈完成：PID ${msg.oldPid ?? '?'} → ${
                  msg.newPid ?? '?'
                }${msg.recoveryMs ? ` (${msg.recoveryMs} ms)` : ''}`
              );
            } else if (msg.event === 'fused') {
              showToast(
                'error',
                `${msg.service} 触发崩溃循环熔断，监管端点已关闭`
              );
            } else if (msg.event === 'protected') {
              showToast('info', '内核 kkill() 显式拒绝终止 PID 1 (/boot/init)');
            }
            break;
          case 'avalanche_event':
            if (msg.phase === 'started') {
              setAvalancheRunning(true);
            } else {
              setAvalancheRunning(false);
            }
            break;
          case 'toast':
            showToast(msg.level, msg.text);
            break;
        }
      },
      (connected) => setWsConnected(connected)
    );
    wsRef.current = conn;
    return () => {
      clearAllStepTimers();
      conn.close();
      wsRef.current = null;
    };
  }, [pushPulse, showToast, clearAllStepTimers]);

  const handleRefreshMetrics = useCallback(
    async (silent = false) => {
      setRefreshingMetrics(true);
      try {
        const { kernelMetrics: next } = await consoleApi.getMetrics();
        setKernelMetrics(next);
        if (!silent) {
          const rv = next.elf.riscv;
          const la = next.elf.loongarch;
          const rvText = rv.available && rv.textBytes !== null ? formatKib(rv.textBytes) : '未构建';
          const laText = la.available && la.textBytes !== null ? formatKib(la.textBytes) : '未构建';
          showToast(
            'success',
            `已实读磁盘 ELF 与源码：${next.source.lines.toLocaleString('en-US')} LOC (${next.source.files} 文件) · RV64 ${rvText} · LA64 ${laText}`
          );
        }
      } catch (err) {
        if (!silent) {
          showToast('error', err instanceof Error ? err.message : String(err));
        }
      } finally {
        setRefreshingMetrics(false);
      }
    },
    [showToast]
  );

  // Fetch initial live ELF/LOC metrics immediately over HTTP as well as via WS
  useEffect(() => {
    void handleRefreshMetrics(true);
  }, [handleRefreshMetrics]);

  // Re-read on-disk ELF/LOC whenever entering View 03 so freshly rebuilt kernels show immediately
  useEffect(() => {
    if (activeTab === 'benchmark') {
      void handleRefreshMetrics(true);
    }
  }, [activeTab, handleRefreshMetrics]);

  // Keyboard support: Escape closes SourceDrawer (priority) or GuidedTourCard;
  // ArrowLeft/ArrowRight step through the guide when open and focus is outside inputs/terminal.
  useEffect(() => {
    if (!sourceDrawerOpen && !guideOpen) return;
    const onKey = (e: KeyboardEvent) => {
      const target = e.target as HTMLElement | null;
      const inEditable = Boolean(target?.closest('input, textarea, select, .xterm'));
      if (e.key === 'Escape') {
        if (sourceDrawerOpen) {
          setSourceDrawerOpen(false);
        } else if (guideOpen && !inEditable) {
          setGuideOpen(false);
        }
        return;
      }
      if (!guideOpen || sourceDrawerOpen || inEditable || e.altKey || e.ctrlKey || e.metaKey) {
        return;
      }
      if (e.key === 'ArrowLeft' && guideStepIdx > 0) {
        e.preventDefault();
        const nextIdx = guideStepIdx - 1;
        const step = GUIDE_STEPS[nextIdx];
        setGuideStepIdx(nextIdx);
        setActiveTab(step.view);
        setSelectedNode(step.focusNode);
        setSourceDrawerMode('node');
      } else if (e.key === 'ArrowRight' && guideStepIdx < GUIDE_STEPS.length - 1) {
        e.preventDefault();
        const nextIdx = guideStepIdx + 1;
        const step = GUIDE_STEPS[nextIdx];
        setGuideStepIdx(nextIdx);
        setActiveTab(step.view);
        setSelectedNode(step.focusNode);
        setSourceDrawerMode('node');
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [sourceDrawerOpen, guideOpen, guideStepIdx]);

  const arch: Arch = snapshot?.arch ?? 'loongarch';
  const profile = ARCH_PROFILES[arch];
  const archElf = kernelMetrics?.elf[arch] ?? null;
  const archViolations = archElf?.symbolGate.violations.length ?? 0;
  const topBarTcbTooltip = kernelMetrics
    ? archElf?.available && archElf.textBytes !== null
      ? `实读 ${archElf.elfPath}：.text ${archElf.textBytes.toLocaleString('en-US')} B (${formatSignedPct(archElf.deltaPct ?? 0)} vs ${kernelMetrics.baselineCommit}) · 实检 ${archElf.symbolGate.definedSymbols} 符号 (${archViolations} 违规) · 纯内核源码 ${kernelMetrics.source.lines.toLocaleString('en-US')} LOC (${kernelMetrics.source.files} 文件) · ${profile.fullName} · ${profile.mmu} · ${profile.blkBus} · ${profile.irqCtrl}`
      : `${archElf?.error ?? '内核 ELF 尚未构建'} · 纯内核源码 ${kernelMetrics.source.lines.toLocaleString('en-US')} LOC (${kernelMetrics.source.files} 文件) · ${profile.fullName}`
    : `${profile.fullName} · ${profile.mmu} · ${profile.blkBus} · ${profile.irqCtrl}`;

  const handleSwitchArch = async (nextArch: Arch) => {
    if (nextArch === arch && snapshot?.ready) return;
    try {
      showToast(
        'info',
        `正在切换至 ${nextArch === 'riscv' ? 'RISC-V 64' : 'LoongArch64'} 实机 QEMU...`
      );
      await consoleApi.switchArch(nextArch);
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    }
  };

  const handleReset = async () => {
    try {
      showToast('info', '正在冷重启干净的临时磁盘副本...');
      await consoleApi.resetSession();
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    }
  };

  const handleKillTarget = async (target: ServiceId | 'sh') => {
    try {
      const { result } = await consoleApi.killService(target);
      if (result.outcome === 'error') {
        showToast('error', result.message);
      }
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    }
  };

  const handleCrashLoop = async (svc: ServiceId) => {
    try {
      showToast('warn', `正在对 ${svc} 执行 5 秒窗连杀熔断测试...`);
      const { result } = await consoleApi.crashLoopService(svc);
      showToast(result.fused ? 'info' : 'warn', result.message);
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    }
  };

  const handleAvalanche = async () => {
    setAvalancheRunning(true);
    try {
      showToast('warn', '正在一条命令同时强杀全部 7 个用户态服务（仅留内核与 PID 1 init）...');
      const { result } = await consoleApi.avalancheKillAll();
      showToast(
        result.recoveredCount === result.killedCount ? 'success' : 'warn',
        result.message
      );
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    } finally {
      setAvalancheRunning(false);
    }
  };

  const handleQuickMountAll = async () => {
    try {
      await consoleApi.mountAll();
      showToast('success', '三卷已就绪：/ (xv6fs) · /mnt (ext2) · /fat (FAT32)');
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    }
  };

  const handleQuickFsck = async () => {
    try {
      const { result } = await consoleApi.runFsck('ext2');
      if (result.ok) {
        showToast('success', `离线自检通过：${result.raw}`);
      } else if (result.mountedRejected) {
        showToast(
          'info',
          'ext2 处于已挂载态，受 vfsd 与后端双重保护拒绝离线 fsck（可在 02 视图执行 umount→fsck→mount）'
        );
      } else {
        showToast('warn', result.raw);
      }
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    }
  };

  const handleRunBench = async (target: VolumeId | 'all') => {
    try {
      showToast('info', `正在实机运行 vfsbench (${target})...`);
      const { results } = await consoleApi.runBench(target);
      setLiveBench((prev) => {
        const next = { ...prev };
        for (const r of results) {
          next[`${r.arch}:${r.volume}`] = r;
        }
        return next;
      });
      const last = results[results.length - 1];
      if (last) {
        showToast(
          'success',
          `vfsbench (${last.volume}) 完成：${(last.wallMs / 1000).toFixed(2)}s（write ${last.writeTicks}t / read ${last.readTicks}t）`
        );
      }
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    }
  };

  const handleRunInvariant = async (test: InvariantTestId) => {
    setRunningInvariant(test);
    const runArch = arch;
    try {
      showToast('info', `正在实机执行 ${test}...`);
      const { result } = await consoleApi.runInvariant(test);
      setInvariantResults((prev) => ({ ...prev, [`${runArch}:${test}`]: result }));
      showToast(result.passed ? 'success' : 'error', result.summary);
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    } finally {
      setRunningInvariant(null);
    }
  };

  const handleQuickSvcRecover = async () => {
    await handleRunInvariant('svcrecovertest');
  };

  const handleRunIpcLab = async (target: IpcLabCaseId | 'all') => {
    setRunningIpcLab(target);
    const runArch = arch;
    try {
      showToast(
        'info',
        target === 'all'
          ? '正在实机运行全部 5 项 IPC 机制攻防与对比实验...'
          : `正在实机运行 ipcdemo ${target}...`
      );
      const { results } = await consoleApi.runIpcLab(target);
      setIpcLabResults((prev) => {
        const next = { ...prev };
        for (const r of results) {
          next[`${runArch}:${r.id}`] = r;
        }
        return next;
      });
      const passed = results.filter((r) => r.passed).length;
      showToast(
        passed === results.length ? 'success' : 'error',
        `ipcdemo ${target} 完成：${passed}/${results.length} 项通过`
      );
    } catch (err) {
      showToast('error', err instanceof Error ? err.message : String(err));
    } finally {
      setRunningIpcLab(null);
    }
  };

  const handleOpenCustomSource = useCallback((title: string, links: SourceLink[]) => {
    setCustomSourceSpec({ title, links });
    setSourceDrawerMode('custom');
    setSourceDrawerOpen(true);
  }, []);

  const drawerLinks: SourceLink[] = useMemo(() => {
    if (sourceDrawerMode === 'custom' && customSourceSpec) {
      return customSourceSpec.links;
    }
    if (sourceDrawerMode === 'topo') {
      return [TOPO_SOURCE_LINK, ...SERVICE_CATALOG.init.sources(arch)];
    }
    if (selectedNode === 'sh') return SH_SOURCES;
    if (selectedNode === 'kernel') return KERNEL_SOURCES(arch);
    return SERVICE_CATALOG[selectedNode].sources(arch);
  }, [sourceDrawerMode, customSourceSpec, selectedNode, arch]);

  const drawerTitle =
    sourceDrawerMode === 'custom' && customSourceSpec
      ? customSourceSpec.title
      : sourceDrawerMode === 'topo'
        ? 'EIPC_TOPO 单向拓扑截断源码'
        : selectedNode === 'sh'
          ? 'sh（用户态 Shell）核心源码'
          : selectedNode === 'kernel'
            ? `纯机制微内核 TCB（${profile.shortLabel}）核心源码`
            : `${SERVICE_CATALOG[selectedNode].displayName} 核心源码`;

  const hasFusedService = useMemo(() => {
    if (!snapshot) return false;
    return Object.values(snapshot.services).some((s) => s.status === 'fused');
  }, [snapshot]);

  const currentGuideStep = GUIDE_STEPS[guideStepIdx] ?? GUIDE_STEPS[0];
  const archGuideOutcomes = useMemo(() => {
    const out: Partial<Record<string, GuideActionOutcome>> = {};
    for (const s of GUIDE_STEPS) {
      const hit = guideOutcomes[`${arch}:${s.id}`];
      if (hit) out[s.id] = hit;
    }
    return out;
  }, [arch, guideOutcomes]);
  const guideVerifiedCount = useMemo(
    () => GUIDE_STEPS.filter((s) => archGuideOutcomes[s.id]?.ok).length,
    [archGuideOutcomes]
  );

  const navigateToGuideStep = useCallback((nextIdx: number, openCard?: boolean) => {
    const clamped = Math.max(0, Math.min(GUIDE_STEPS.length - 1, nextIdx));
    const step = GUIDE_STEPS[clamped];
    setGuideStepIdx(clamped);
    setActiveTab(step.view);
    setSelectedNode(step.focusNode);
    setSourceDrawerMode('node');
    if (openCard !== undefined) {
      setGuideOpen(openCard);
    }
  }, []);

  const handleToggleGuide = useCallback(() => {
    setGuideOpen((prev) => {
      const next = !prev;
      if (next) {
        const step = GUIDE_STEPS[guideStepIdx] ?? GUIDE_STEPS[0];
        setActiveTab(step.view);
        setSelectedNode(step.focusNode);
      }
      return next;
    });
  }, [guideStepIdx]);

  const handleRunGuideStep = useCallback(async () => {
    const step = GUIDE_STEPS[guideStepIdx] ?? GUIDE_STEPS[0];
    if (!snapshot?.ready) {
      showToast('warn', '实机 QEMU 正在冷启动，请稍候...');
      return;
    }
    if (snapshot.busy || runningGuideStepId !== null) {
      showToast('warn', '当前已有实机命令正在执行，请稍候...');
      return;
    }

    setRunningGuideStepId(step.id);
    const runArch = arch;
    try {
      if (step.requiresCleanServices && hasFusedService) {
        showToast('info', '检测到已熔断服务，正在自动冷重启干净副本后执行本步演示...');
        await consoleApi.resetSession();
      }
      const outcome = await executeGuideStepAction(step.id, runArch, {
        setActiveTab,
        setSelectedNode,
        onBenchResult: (r) =>
          setLiveBench((prev) => ({ ...prev, [`${r.arch}:${r.volume}`]: r })),
        onIpcLabResults: (results) =>
          setIpcLabResults((prev) => {
            const next = { ...prev };
            for (const r of results) {
              next[`${r.arch}:${r.id}`] = r;
            }
            return next;
          }),
        onKernelMetrics: (m) => setKernelMetrics(m),
        onOpenSources: handleOpenCustomSource,
        onToast: showToast,
      });
      setGuideOutcomes((prev) => ({ ...prev, [`${runArch}:${step.id}`]: outcome }));
      showToast(outcome.ok ? 'success' : 'warn', outcome.summary);
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err);
      setGuideOutcomes((prev) => ({
        ...prev,
        [`${runArch}:${step.id}`]: { ok: false, summary: msg, at: Date.now() },
      }));
      showToast('error', `导览演示执行失败：${msg}`);
    } finally {
      setRunningGuideStepId(null);
    }
  }, [
    guideStepIdx,
    snapshot?.ready,
    snapshot?.busy,
    runningGuideStepId,
    arch,
    hasFusedService,
    handleOpenCustomSource,
    showToast,
  ]);

  return (
    <div className="console-shell">
      {toast && (
        <div className={`toast-float ${toast.level}`} role="status">
          {toast.text}
        </div>
      )}

      {/* ====== Top Braun Instrument Bar (50px) ====== */}
      <header className="top-bar">
        <div className="brand-group">
          <span className="brand-led" />
          <span className="brand-title">HN-xv6</span>
          <span className="brand-sub">双架构纯机制微内核实机控制台</span>
        </div>

        <nav className="view-tabs" aria-label="控制台主视图切换">
          <button
            type="button"
            className={`view-tab ${activeTab === 'topology' ? 'active' : ''}`}
            onClick={() => setActiveTab('topology')}
          >
            01 分层拓扑与 IPC 自愈
          </button>
          <button
            type="button"
            className={`view-tab ${activeTab === 'volumes' ? 'active' : ''}`}
            onClick={() => setActiveTab('volumes')}
          >
            02 三卷文件系统
          </button>
          <button
            type="button"
            className={`view-tab ${activeTab === 'benchmark' ? 'active' : ''}`}
            onClick={() => setActiveTab('benchmark')}
          >
            03 双架构性能基准
          </button>
          <button
            type="button"
            className={`view-tab ${activeTab === 'ipc_lab' ? 'active' : ''}`}
            onClick={() => setActiveTab('ipc_lab')}
          >
            04 IPC 机制实验
          </button>
        </nav>

        <div className="top-right">
          <div className="arch-switch" role="group" aria-label="目标架构切换">
            <button
              type="button"
              className={`arch-btn ${arch === 'riscv' ? 'active' : ''}`}
              disabled={Boolean(snapshot?.busy)}
              onClick={() => void handleSwitchArch('riscv')}
            >
              RV64
            </button>
            <button
              type="button"
              className={`arch-btn ${arch === 'loongarch' ? 'active' : ''}`}
              disabled={Boolean(snapshot?.busy)}
              onClick={() => void handleSwitchArch('loongarch')}
            >
              LA64
            </button>
          </div>
          <div
            className={`tcb-badge ${archElf?.available && archViolations > 0 ? 'has-violation' : ''}`}
            title={topBarTcbTooltip}
          >
            {!kernelMetrics ? (
              <>
                TCB <strong>实读 ELF…</strong>
              </>
            ) : archElf?.available && archElf.textBytes !== null ? (
              <>
                TCB <strong>{formatKib(archElf.textBytes)}</strong> ·{' '}
                {archElf.symbolGate.rulesChecked === 0 ? (
                  <strong>无 .symtab</strong>
                ) : (
                  <>
                    FS/驱动{' '}
                    <strong className={archViolations > 0 ? 'tcb-violation' : undefined}>
                      {archViolations}
                    </strong>{' '}
                    残留 ({archElf.symbolGate.rulesChecked}/{archElf.symbolGate.rulesTotal})
                  </>
                )}
              </>
            ) : (
              <>
                TCB <strong>ELF 未构建</strong> · 源码{' '}
                <strong>{kernelMetrics.source.lines.toLocaleString('en-US')}</strong> LOC
              </>
            )}
          </div>
        </div>
      </header>

      {/* ====== Core Dual-Module Workspace ====== */}
      <main className="workspace">
        <section className="mod-a" aria-label="主视图工作区">
          {activeTab === 'topology' && (
            <>
              <div className="mod-header">
                <div className="mod-title-group">
                  <span className="mod-title">分层隔离架构与 IPC 通信图谱</span>
                </div>
                <div className="legend-row">
                  <span className="legend-item">
                    <span className="legend-swatch" />
                    同步 IPC (严禁逆向)
                  </span>
                  <span className="legend-item">
                    <span className="legend-swatch notify" />
                    CAP_N 异步通知
                  </span>
                  <span className="legend-item">
                    <span className="legend-swatch selected" />
                    当前选中链路
                  </span>
                  <span className="legend-item">
                    <span className="legend-swatch init" />
                    init 监管重启
                  </span>
                </div>
              </div>

              <TopologyGraph
                snapshot={snapshot}
                arch={arch}
                kernelMetrics={kernelMetrics}
                selectedNode={selectedNode}
                activePulses={pulses}
                latestRelayPulse={latestRelayPulse}
                latestRelayReceivedAt={latestRelayReceivedAt}
                onSelectNode={(node) => {
                  setSelectedNode(node);
                  setSourceDrawerMode('node');
                }}
                onOpenTopoSource={() => {
                  setSourceDrawerMode('topo');
                  setSourceDrawerOpen(true);
                }}
              />

              <NodeDeck
                arch={arch}
                selectedNode={selectedNode}
                snapshot={snapshot}
                kernelMetrics={kernelMetrics}
                activeStepIndex={
                  selectedNode !== 'sh' && selectedNode !== 'kernel'
                    ? (recoverySteps[selectedNode] ?? null)
                    : null
                }
                busy={Boolean(snapshot?.busy)}
                ready={Boolean(snapshot?.ready)}
                hasFusedService={hasFusedService}
                avalancheRunning={avalancheRunning}
                onKill={(target) => void handleKillTarget(target)}
                onCrashLoop={(svc) => void handleCrashLoop(svc)}
                onAvalanche={() => void handleAvalanche()}
                onReset={() => void handleReset()}
                onRunKernelGuardCheck={() => void handleRunInvariant('dvmmap_pmem')}
                onOpenSource={() => {
                  setSourceDrawerMode('node');
                  setSourceDrawerOpen(true);
                }}
                onOpenTopoSource={() => {
                  setSourceDrawerMode('topo');
                  setSourceDrawerOpen(true);
                }}
                onOpenCustomSource={handleOpenCustomSource}
                onSelectNode={(node) => setSelectedNode(node)}
              />
            </>
          )}

          <div
            style={{
              display: activeTab === 'volumes' ? 'flex' : 'none',
              flexDirection: 'column',
              flex: 1,
              minHeight: 0,
            }}
          >
            <VolumeExplorer
              active={activeTab === 'volumes'}
              snapshot={snapshot}
              onKillService={handleKillTarget}
              onReset={handleReset}
              onToast={showToast}
            />
          </div>

          {activeTab === 'benchmark' && (
            <BenchmarkView
              arch={arch}
              snapshot={snapshot}
              kernelMetrics={kernelMetrics}
              refreshingMetrics={refreshingMetrics}
              liveBench={liveBench}
              invariantResults={invariantResults}
              runningInvariant={runningInvariant}
              onRefreshMetrics={() => handleRefreshMetrics(false)}
              onRunBench={(target) => handleRunBench(target)}
              onRunInvariant={(test) => handleRunInvariant(test)}
            />
          )}

          {activeTab === 'ipc_lab' && (
            <IpcLabView
              arch={arch}
              snapshot={snapshot}
              results={ipcLabResults}
              runningTarget={runningIpcLab}
              onRunTarget={(target) => handleRunIpcLab(target)}
              onReset={() => void handleReset()}
              onOpenSources={handleOpenCustomSource}
            />
          )}

          <GuidedTourCard
            open={guideOpen}
            arch={arch}
            step={currentGuideStep}
            totalSteps={GUIDE_STEPS.length}
            verifiedCount={guideVerifiedCount}
            outcome={archGuideOutcomes[currentGuideStep.id]}
            running={runningGuideStepId === currentGuideStep.id}
            ready={Boolean(snapshot?.ready)}
            busy={Boolean(snapshot?.busy)}
            onPrev={() => navigateToGuideStep(guideStepIdx - 1, true)}
            onNext={() => navigateToGuideStep(guideStepIdx + 1, true)}
            onRunStep={() => void handleRunGuideStep()}
            onOpenSource={() =>
              handleOpenCustomSource(
                currentGuideStep.sourceTitle(arch),
                currentGuideStep.sources(arch)
              )
            }
            onClose={() => setGuideOpen(false)}
          />

          <SourceDrawer
            open={sourceDrawerOpen}
            title={drawerTitle}
            links={drawerLinks}
            onClose={() => setSourceDrawerOpen(false)}
          />
        </section>

        <TerminalPane
          ref={termRef}
          snapshot={snapshot}
          arch={arch}
          wsConnected={wsConnected}
          onUserStdin={(data) => wsRef.current?.send({ type: 'stdin', data })}
          onQuickMountAll={() => void handleQuickMountAll()}
          onQuickFsck={() => void handleQuickFsck()}
          onQuickSvcRecover={() => void handleQuickSvcRecover()}
          onCtrlP={() => wsRef.current?.send({ type: 'ctrl_p' })}
          onReset={() => void handleReset()}
        />
      </main>

      <GuidedTourBar
        open={guideOpen}
        stepIndex={guideStepIdx}
        outcomes={archGuideOutcomes}
        runningStepId={runningGuideStepId}
        ready={Boolean(snapshot?.ready)}
        busy={Boolean(snapshot?.busy)}
        onToggleOpen={handleToggleGuide}
        onSelectStep={navigateToGuideStep}
        onRunCurrent={() => void handleRunGuideStep()}
      />
    </div>
  );
}
