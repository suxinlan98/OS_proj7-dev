// SPDX-License-Identifier: BSD-2-Clause
// Proactive, self-paced Architectural Walkthrough Deck (in-flow inside MOD.A, zero diagram overlap)
// + live animated GuideSpotlight ring tracking exact SVG/DOM [data-guide-target] regions.

import { useEffect, useState, type RefObject } from 'react';
import type { Arch } from '../../shared/protocol';
import {
  GUIDE_STEPS,
  type GuideActionOutcome,
  type GuideStep,
  type GuideTab,
} from '../scenarios/guide';
import { GuideDiagram } from './GuideDiagram';

interface SpotlightRect {
  left: number;
  top: number;
  width: number;
  height: number;
  beaconPos: 'above-left' | 'above-right' | 'straddle-right';
}

interface GuideSpotlightProps {
  open: boolean;
  activeTab: GuideTab;
  step: GuideStep;
  containerRef: RefObject<HTMLElement | null>;
}

/**
 * Tracks `[data-guide-target="<step.spotlightTarget>"]` inside `.mod-a` and renders
 * a non-blocking (`pointer-events: none`) pulsing Braun-orange focus ring + beacon pill.
 */
export function GuideSpotlight({
  open,
  activeTab,
  step,
  containerRef,
}: GuideSpotlightProps) {
  const [rect, setRect] = useState<SpotlightRect | null>(null);

  useEffect(() => {
    // Step 8 uses TopologyGraph's exact SVG stair-step outline so init + procd
    // stay visually outside the 8-restartable-service avalanche highlight.
    if (
      !open ||
      activeTab !== step.view ||
      step.spotlightTarget === 'topo-avalanche-zone'
    ) {
      setRect(null);
      return;
    }

    const container = containerRef.current;
    if (!container) return;

    const pad = 2;
    let rafId: number | null = null;

    const measure = () => {
      const target = container.querySelector(
        `[data-guide-target="${step.spotlightTarget}"]`
      );
      if (!target) {
        setRect(null);
        return;
      }
      const cBox = container.getBoundingClientRect();
      const tBox = target.getBoundingClientRect();
      if (tBox.width < 4 || tBox.height < 4) {
        setRect(null);
        return;
      }

      // Clamp inside the upper canvas area above the in-flow deck so the ring never spills over it
      const deckEl = container.querySelector('.guide-deck');
      const maxBottom = deckEl
        ? Math.max(80, deckEl.getBoundingClientRect().top - cBox.top - 4)
        : cBox.height - 4;

      // Reserve 40px at top to stay clear of the MOD.A tab header bar.
      const rawLeft = tBox.left - cBox.left - pad;
      const rawTop = tBox.top - cBox.top - pad;
      const left = Math.max(4, Math.min(cBox.width - 24, rawLeft));
      const top = Math.max(40, Math.min(maxBottom - 24, rawTop));
      const width = Math.max(
        20,
        Math.min(cBox.width - left - 4, tBox.width + pad * 2 - (left - rawLeft))
      );
      const height = Math.max(
        20,
        Math.min(maxBottom - top, tBox.height + pad * 2 - (top - rawTop))
      );

      // Keep the beacon straddling the top-right edge of the spotlight ring for topology
      // targets so it never overlaps protocol pills in the lane gaps above cards.
      const nearRight = left > cBox.width - 270;
      const isTopoTarget = step.spotlightTarget.startsWith('topo-');
      const beaconPos: SpotlightRect['beaconPos'] =
        isTopoTarget || top < 92
          ? 'straddle-right'
          : nearRight
            ? 'above-right'
            : 'above-left';
      setRect({ left, top, width, height, beaconPos });
    };

    // Coalesce bursty resize/scroll events to one layout read per animation frame.
    const scheduleMeasure = () => {
      if (rafId !== null) window.cancelAnimationFrame(rafId);
      rafId = window.requestAnimationFrame(() => {
        rafId = null;
        measure();
      });
    };

    // Delayed second pass captures final positions after tab transitions and font loads.
    scheduleMeasure();
    const settleTimer = window.setTimeout(scheduleMeasure, 90);

    const ro = new ResizeObserver(scheduleMeasure);
    ro.observe(container);
    const targetEl = container.querySelector(
      `[data-guide-target="${step.spotlightTarget}"]`
    );
    if (targetEl) ro.observe(targetEl);

    window.addEventListener('resize', scheduleMeasure);
    // Capture-phase scroll listener catches inner scrollable panels.
    container.addEventListener('scroll', scheduleMeasure, true);

    return () => {
      if (rafId !== null) window.cancelAnimationFrame(rafId);
      window.clearTimeout(settleTimer);
      ro.disconnect();
      window.removeEventListener('resize', scheduleMeasure);
      container.removeEventListener('scroll', scheduleMeasure, true);
    };
  }, [open, activeTab, step.id, step.view, step.spotlightTarget, containerRef]);

  if (!open || activeTab !== step.view || !rect) return null;

  return (
    <div className="guide-spotlight-layer" aria-hidden="true">
      <div
        className="guide-spotlight-ring"
        style={{
          left: rect.left,
          top: rect.top,
          width: rect.width,
          height: rect.height,
        }}
      >
        <div className={`guide-spotlight-beacon ${rect.beaconPos}`}>
          <span className="guide-beacon-dot" />
          <span>
            0{step.index} · {step.spotlightLabel}
          </span>
        </div>
      </div>
    </div>
  );
}

// `slowMotion` only paces UI animations and phase banners, never guest metrics.
interface GuidedTourDeckProps {
  open: boolean;
  arch: Arch;
  stepIndex: number;
  outcomes: Partial<Record<string, GuideActionOutcome>>;
  runningPhase: string | null;
  running: boolean;
  ready: boolean;
  busy: boolean;
  slowMotion: boolean;
  onSelectStep: (idx: number) => void;
  onToggleSlowMotion: () => void;
  onRunStep: () => void;
  onOpenSource: () => void;
  onSkip: () => void;
}

/**
 * In-flow Architectural Walkthrough Deck docked naturally at the bottom of MOD.A
 * (replaces NodeDeck while active so 100% of all 4 topology tiers & views remain unobstructed).
 */
export function GuidedTourDeck({
  open,
  arch,
  stepIndex,
  outcomes,
  runningPhase,
  running,
  ready,
  busy,
  slowMotion,
  onSelectStep,
  onToggleSlowMotion,
  onRunStep,
  onOpenSource,
  onSkip,
}: GuidedTourDeckProps) {
  if (!open) return null;

  const step = GUIDE_STEPS[stepIndex] ?? GUIDE_STEPS[0];
  const outcome = outcomes[step.id];
  const totalSteps = GUIDE_STEPS.length;
  const isFirst = stepIndex === 0;
  const isLast = stepIndex === totalSteps - 1;
  const progressPct = Math.round(((stepIndex + 1) / totalSteps) * 100);
  const verifiedCount = GUIDE_STEPS.filter((s) => outcomes[s.id]?.ok).length;

  return (
    <section
      className="guide-deck"
      aria-label={`架构导览：第 ${step.index} / ${totalSteps} 项`}
    >
      <div className="guide-progress-rail" aria-hidden="true">
        <div className="guide-progress-fill" style={{ width: `${progressPct}%` }} />
      </div>

      {/* Header: Stepper + Title + Source + Skip */}
      <div className="guide-deck-head">
        <div className="guide-deck-head-left">
          <span className="guide-step-badge">架构导览</span>
          <div className="guide-stepper" role="tablist" aria-label="架构导览步骤">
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
                  title={`0${s.index} · ${s.shortTitle}${done ? '（已实机验证）' : ''}`}
                  onClick={() => onSelectStep(idx)}
                >
                  {done && !active ? '✓' : s.index}
                </button>
              );
            })}
          </div>
          <span className="guide-cat-pill">{step.badge}</span>
          <h3 className="guide-callout-title">{step.title}</h3>
        </div>

        <div className="guide-head-actions">
          <button
            type="button"
            className="chip-btn"
            onClick={onOpenSource}
            title="打开源码抽屉核对本项对应的真实内核/服务实现"
          >
            &lt;/&gt; 源码
          </button>
          <button
            type="button"
            className="guide-skip-btn"
            onClick={onSkip}
            title="退出架构导览并切回节点诊断与自由验证模式（随时可在顶栏重新打开）"
          >
            跳过导览 ✕
          </button>
        </div>
      </div>

      {/* Body: Concise technical briefing + bespoke SVG schematic */}
      <div className="guide-deck-body">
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

          {running && runningPhase && (
            <div className="guide-phase-banner">
              <span className="guide-phase-dot" />
              <span>{runningPhase}</span>
              {slowMotion && <span className="guide-phase-slow-tag">慢动作观察模式</span>}
            </div>
          )}

          {!running && outcome && (
            <div className={`guide-outcome ${outcome.ok ? 'ok' : 'warn'}`}>
              <strong>{outcome.ok ? '✓ 实机验证通过' : '⚠ 执行完成'}：</strong>
              <span>{outcome.summary}</span>
            </div>
          )}
        </div>

        <div className="guide-diagram-col">
          <div className="guide-diagram-frame">
            <GuideDiagram id={step.diagramId} arch={arch} />
          </div>
          <div className="guide-diagram-caption">{step.diagramCaption}</div>
        </div>
      </div>

      {/* Footer: Navigation + Slow-Motion control + On-demand QEMU Demo CTA */}
      <div className="guide-deck-foot">
        <div className="guide-foot-left">
          <button
            type="button"
            className="guide-nav-btn"
            disabled={isFirst}
            onClick={() => onSelectStep(stepIndex - 1)}
          >
            ← 上一项
          </button>
          <span className="guide-progress-text">
            已实测 <strong>{verifiedCount}</strong>/{totalSteps} · ←/→ 切步 · Esc 自由验证
          </span>
        </div>

        <div className="guide-foot-right">
          <button
            type="button"
            className={`guide-slow-btn ${slowMotion ? 'active' : ''}`}
            onClick={onToggleSlowMotion}
            title="开启慢动作：将 IPC 逐跳动画、脉冲高亮与多阶段演示放慢至 0.3×，不改变实机测量耗时"
          >
            {slowMotion ? '● 慢动作 0.3×' : '○ 慢动作'}
          </button>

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
                ? '右侧实机执行中…'
                : outcome?.ok
                  ? '重新实机演示'
                  : step.actionLabel}
            </span>
          </button>

          {isLast ? (
            <button
              type="button"
              className="guide-nav-btn primary"
              onClick={onSkip}
            >
              进入自由验证 ✓
            </button>
          ) : (
            <button
              type="button"
              className="guide-nav-btn primary"
              onClick={() => onSelectStep(stepIndex + 1)}
            >
              下一项 →
            </button>
          )}
        </div>
      </div>
    </section>
  );
}
