// SPDX-License-Identifier: BSD-2-Clause
// Self-paced Interactive Illustrated Guided Tour (Floating/Docked Callout Card + Bottom Stepper Bar).
// Replaces audio TTS theater with friendly Chinese text, bespoke SVG schematics, source jumps,
// and user-triggered live QEMU verification.

import type { Arch } from '../../shared/protocol';
import {
  GUIDE_STEPS,
  type GuideActionOutcome,
  type GuideStep,
} from '../scenarios/guide';
import { GuideDiagram } from './GuideDiagram';

interface GuidedTourCardProps {
  open: boolean;
  arch: Arch;
  step: GuideStep;
  totalSteps: number;
  verifiedCount: number;
  outcome?: GuideActionOutcome;
  running: boolean;
  ready: boolean;
  busy: boolean;
  onPrev: () => void;
  onNext: () => void;
  onRunStep: () => void;
  onOpenSource: () => void;
  onClose: () => void;
}

export function GuidedTourCard({
  open,
  arch,
  step,
  totalSteps,
  verifiedCount,
  outcome,
  running,
  ready,
  busy,
  onPrev,
  onNext,
  onRunStep,
  onOpenSource,
  onClose,
}: GuidedTourCardProps) {
  if (!open) return null;

  const isFirst = step.index === 1;
  const isLast = step.index === totalSteps;

  return (
    <aside
      className="guide-callout"
      role="region"
      aria-label={`交互图文导览：步骤 ${step.index}/${totalSteps}`}
    >
      <div className="guide-callout-head">
        <div className="guide-callout-title-row">
          <span className="guide-step-badge">
            STEP 0{step.index} / 0{totalSteps}
          </span>
          <span className="guide-cat-pill">{step.badge}</span>
          <h3 className="guide-callout-title">{step.title}</h3>
        </div>
        <div className="guide-head-actions">
          <button
            type="button"
            className="chip-btn"
            onClick={onOpenSource}
            title="打开右侧源码抽屉核对本步对应的真实内核/服务实现"
          >
            &lt;/&gt; 看对应源码
          </button>
          <button
            type="button"
            className="guide-collapse-btn"
            onClick={onClose}
            title="收起引导框（进度与实机验证记录会保留在底部导览栏）"
          >
            ▾ 收起引导
          </button>
        </div>
      </div>

      <div className="guide-callout-body">
        {/* Left: Friendly structured explanation */}
        <div className="guide-text-col">
          <p className="guide-summary">{step.summary}</p>

          <ul className="guide-points">
            {step.keyPoints.map((pt) => (
              <li key={pt.label}>
                <strong>{pt.label}：</strong>
                <span>{pt.text}</span>
              </li>
            ))}
          </ul>

          <div className="guide-focus-cue">
            <span className="guide-cue-tag">👀 观察焦点</span>
            <span>{step.focusCue}</span>
          </div>

          <div className="guide-tip">
            <span className="guide-tip-tag">小贴士</span>
            <span>{step.tip}</span>
          </div>

          {outcome && (
            <div className={`guide-outcome ${outcome.ok ? 'ok' : 'warn'}`}>
              <strong>{outcome.ok ? '✓ 本步实机验证通过' : '⚠ 执行完成（请查看终端）'}：</strong>
              <span>{outcome.summary}</span>
            </div>
          )}
        </div>

        {/* Right: Bespoke inline SVG schematic */}
        <div className="guide-diagram-col">
          <div className="guide-diagram-frame">
            <GuideDiagram id={step.diagramId} arch={arch} />
          </div>
          <div className="guide-diagram-caption">{step.diagramCaption}</div>
        </div>
      </div>

      <div className="guide-callout-foot">
        <div className="guide-foot-left">
          <button
            type="button"
            className="guide-nav-btn"
            disabled={isFirst}
            onClick={onPrev}
          >
            ← 上一步
          </button>
          <span className="guide-progress-text">
            已实机验证 <strong>{verifiedCount}</strong> / {totalSteps} 步 · 完全由你掌控节奏
          </span>
        </div>

        <div className="guide-foot-right">
          <button
            type="button"
            className={`guide-run-btn ${outcome?.ok ? 'rerun' : ''}`}
            disabled={!ready || busy || running}
            onClick={onRunStep}
            title={step.actionHint}
          >
            <span>{running ? '⏳' : outcome?.ok ? '↻' : '▶'}</span>
            <span>
              {running
                ? '正在右侧实机执行...'
                : outcome?.ok
                  ? '重新运行本步演示'
                  : step.actionLabel}
            </span>
          </button>

          {isLast ? (
            <button
              type="button"
              className="guide-nav-btn primary"
              onClick={onClose}
            >
              完成导览 · 自由探索 ✓
            </button>
          ) : (
            <button
              type="button"
              className="guide-nav-btn primary"
              onClick={onNext}
            >
              下一步 →
            </button>
          )}
        </div>
      </div>
    </aside>
  );
}

interface GuidedTourBarProps {
  open: boolean;
  stepIndex: number;
  outcomes: Partial<Record<string, GuideActionOutcome>>;
  runningStepId: string | null;
  ready: boolean;
  busy: boolean;
  onToggleOpen: () => void;
  onSelectStep: (idx: number, openCard?: boolean) => void;
  onRunCurrent: () => void;
}

export function GuidedTourBar({
  open,
  stepIndex,
  outcomes,
  runningStepId,
  ready,
  busy,
  onToggleOpen,
  onSelectStep,
  onRunCurrent,
}: GuidedTourBarProps) {
  const current = GUIDE_STEPS[stepIndex] ?? GUIDE_STEPS[0];
  const currentOutcome = outcomes[current.id];
  const isRunning = runningStepId === current.id;
  const verifiedCount = GUIDE_STEPS.filter((s) => outcomes[s.id]?.ok).length;

  return (
    <footer className="bottom-bar" aria-label="底部交互式图文导览栏">
      <div className="guide-bar-left">
        <button
          type="button"
          className={`guide-toggle-btn ${open ? 'open' : ''}`}
          onClick={onToggleOpen}
          title={open ? '收起图文引导框，回到完整视图' : '展开交互式图文导览（配 SVG 原理图与实机一键演示）'}
        >
          <span aria-hidden="true">{open ? '▾' : '🧭'}</span>
          <span>{open ? '收起引导' : '图文导览'}</span>
        </button>

        <div className="guide-stepper" role="tablist" aria-label="导览步骤快速跳转">
          {GUIDE_STEPS.map((s, idx) => {
            const done = Boolean(outcomes[s.id]?.ok);
            const active = idx === stepIndex;
            return (
              <button
                key={s.id}
                type="button"
                role="tab"
                aria-selected={active}
                className={`guide-step-pill ${active ? 'active' : ''} ${done ? 'done' : ''}`}
                title={`步骤 0${s.index} · ${s.shortTitle}${done ? '（已实机验证）' : ''}`}
                onClick={() => onSelectStep(idx, true)}
              >
                {done && !active ? '✓' : s.index}
              </button>
            );
          })}
        </div>
      </div>

      <button
        type="button"
        className="guide-bar-preview"
        onClick={onToggleOpen}
        title="点击展开/收起本步图文与 SVG 原理配图"
      >
        <span className="guide-preview-step">
          0{current.index}/0{GUIDE_STEPS.length} · {current.shortTitle}
        </span>
        <span className="guide-preview-text">
          {currentOutcome?.ok
            ? `✓ ${currentOutcome.summary}`
            : `${current.title} — 点击展开配图讲解`}
        </span>
      </button>

      <div className="guide-bar-right">
        <span className="guide-bar-count" title="已完成实机验证的导览步骤数">
          已验 {verifiedCount}/{GUIDE_STEPS.length}
        </span>
        <button
          type="button"
          className="guide-bar-btn"
          disabled={stepIndex <= 0}
          onClick={() => onSelectStep(stepIndex - 1, open)}
          title="上一步"
        >
          ←
        </button>
        <button
          type="button"
          className="guide-bar-btn"
          disabled={stepIndex >= GUIDE_STEPS.length - 1}
          onClick={() => onSelectStep(stepIndex + 1, open)}
          title="下一步"
        >
          →
        </button>
        <button
          type="button"
          className="guide-bar-run"
          disabled={!ready || busy || isRunning}
          onClick={onRunCurrent}
          title={current.actionHint}
        >
          {isRunning ? '执行中…' : '▶ 演示本步'}
        </button>
      </div>
    </footer>
  );
}
