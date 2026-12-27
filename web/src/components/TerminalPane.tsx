// SPDX-License-Identifier: BSD-2-Clause
// MOD.B // LIVE QEMU PTY: real xterm.js serial console connected over WebSocket,
// with line-aware highlight coloring, categorized quick-command palette, and tactile keycaps.

import { forwardRef, useEffect, useImperativeHandle, useRef, useState } from 'react';
import { FitAddon } from '@xterm/addon-fit';
import { Terminal } from '@xterm/xterm';
import { ARCH_PROFILES } from '../../shared/catalog';
import type {
  Arch,
  InvariantTestId,
  IpcLabCaseId,
  ServiceId,
  SessionSnapshot,
  VolumeId,
} from '../../shared/protocol';

export interface TerminalPaneHandle {
  write: (chunk: string) => void;
  reset: (banner?: string) => void;
}

export type QuickCommandAction =
  | { kind: 'ctrl_p' }
  | { kind: 'mount_all' }
  | { kind: 'fsck_ext2' }
  | { kind: 'kill'; target: ServiceId }
  | { kind: 'avalanche' }
  | { kind: 'invariant'; test: InvariantTestId }
  | { kind: 'ipc_lab'; target: IpcLabCaseId | 'all' }
  | { kind: 'bench'; volume: VolumeId }
  | { kind: 'exec'; command: string; timeoutMs?: number };

export type CommandCategoryId = 'system' | 'storage' | 'ipc' | 'recovery' | 'bench';

interface QuickCommandItem {
  id: string;
  category: CommandCategoryId;
  label: string;
  cmdPreview: string;
  desc: string;
  tone?: 'default' | 'danger' | 'accent';
  action: QuickCommandAction;
}

const COMMAND_CATEGORIES: Array<{ id: CommandCategoryId; label: string }> = [
  { id: 'system', label: '系统进程' },
  { id: 'storage', label: '三卷存储' },
  { id: 'ipc', label: 'IPC 安全' },
  { id: 'recovery', label: '故障自愈' },
  { id: 'bench', label: '性能回归' },
];

// ---- Quick Command Palette ----
const QUICK_COMMANDS: QuickCommandItem[] = [
  // 系统与进程
  {
    id: 'sys_ps',
    category: 'system',
    label: '全量进程与服务表',
    cmdPreview: 'ps',
    desc: '经 init (srvlist) 与 procd (proclist) 聚合打印全部常驻服务与用户进程',
    tone: 'accent',
    action: { kind: 'ctrl_p' },
  },
  {
    id: 'sys_ps_svc',
    category: 'system',
    label: '只读服务目录 (9 服务)',
    cmdPreview: 'ps -s',
    desc: '直连 init CAP_NAME_SRVD 打印常驻服务 PID、Tier 与状态',
    action: { kind: 'exec', command: 'ps -s' },
  },
  {
    id: 'sys_ls_root',
    category: 'system',
    label: '查看根目录文件',
    cmdPreview: 'ls /',
    desc: '列出根卷 xv6fs 文件与可执行工具',
    action: { kind: 'exec', command: 'ls /' },
  },
  {
    id: 'sys_constest',
    category: 'system',
    label: '终端行规程测试',
    cmdPreview: 'constest',
    desc: '验证 consoled / uartd 规范行规程与收发路径',
    action: { kind: 'exec', command: 'constest', timeoutMs: 35000 },
  },
  {
    id: 'sys_fdtest',
    category: 'system',
    label: 'FD 与管道隔离测试',
    cmdPreview: 'fdtest',
    desc: '验证 vfsd 统一 FD 表、dup/close 与管道语义',
    action: { kind: 'exec', command: 'fdtest', timeoutMs: 35000 },
  },
  {
    id: 'sys_envtest',
    category: 'system',
    label: '进程环境与参数验证',
    cmdPreview: 'envtest',
    desc: '验证 exec 参数传递与用户态栈布局',
    action: { kind: 'exec', command: 'envtest', timeoutMs: 35000 },
  },
  {
    id: 'sys_cowtest',
    category: 'system',
    label: 'COW 写时复制虚存',
    cmdPreview: 'cowtest',
    desc: '验证双架构 fork() COW 页分裂与引用计数回收',
    action: { kind: 'exec', command: 'cowtest', timeoutMs: 45000 },
  },

  // 三卷与存储
  {
    id: 'sto_mount_all',
    category: 'storage',
    label: '一键挂载三卷',
    cmdPreview: 'mount ext2 /mnt; mount fat32 /fat',
    desc: '同时挂载 /mnt (ext2) 与 /fat (FAT32) 并同步拓扑与视图 02',
    tone: 'accent',
    action: { kind: 'mount_all' },
  },
  {
    id: 'sto_ls_mnt',
    category: 'storage',
    label: '查看 ext2 (/mnt)',
    cmdPreview: 'ls /mnt',
    desc: '列出 ext2 挂载卷目录项',
    action: { kind: 'exec', command: 'ls /mnt' },
  },
  {
    id: 'sto_ls_fat',
    category: 'storage',
    label: '查看 FAT32 (/fat)',
    cmdPreview: 'ls /fat',
    desc: '列出 FAT32（含 LFN 长文件名）挂载卷目录项',
    action: { kind: 'exec', command: 'ls /fat' },
  },
  {
    id: 'sto_fsck_ext2',
    category: 'storage',
    label: '离线自检 ext2',
    cmdPreview: 'fsck ext2',
    desc: '已挂载时触发保护拒绝；卸载后执行离线一致性检查',
    action: { kind: 'fsck_ext2' },
  },
  {
    id: 'sto_fscktest',
    category: 'storage',
    label: '脏位自愈全套回归',
    cmdPreview: 'fscktest',
    desc: '验证 ext2 / FAT32 脏位挂载自愈、已挂载拒绝与孤儿回收',
    action: { kind: 'invariant', test: 'fscktest' },
  },
  {
    id: 'sto_bcachetest',
    category: 'storage',
    label: '私有 bcache 验证',
    cmdPreview: 'bcachetest',
    desc: '验证用户态 128 块独立 LRU 块缓存一致性',
    action: { kind: 'exec', command: 'bcachetest', timeoutMs: 45000 },
  },

  // IPC 与安全
  {
    id: 'ipc_demo_all',
    category: 'ipc',
    label: 'IPC 5 项全套实验',
    cmdPreview: 'ipcdemo all',
    desc: '运行全部 5 项攻防/对比实验并同步刷新视图 04 泳道图',
    tone: 'accent',
    action: { kind: 'ipc_lab', target: 'all' },
  },
  {
    id: 'ipc_demo_topo',
    category: 'ipc',
    label: 'EIPC_TOPO 死锁截断',
    cmdPreview: 'ipcdemo topo',
    desc: '实机验证同层/逆向调用返回 EIPC_TOPO (-7) 与 CAP_N 上行',
    action: { kind: 'ipc_lab', target: 'topo' },
  },
  {
    id: 'ipc_demo_async',
    category: 'ipc',
    label: 'AsyncCall 并发管线',
    cmdPreview: 'ipcdemo async',
    desc: '对比 6 笔慢请求同步串行 vs 非阻塞并发管线 (peak=6)',
    action: { kind: 'ipc_lab', target: 'async' },
  },
  {
    id: 'ipc_ipctest',
    category: 'ipc',
    label: 'IPC 19 项核心回归',
    cmdPreview: 'ipctest',
    desc: '运行完整 19 项能力授权、FROZEN 装配、动态 kpool、timerd 与 AsyncCall 回归',
    action: { kind: 'invariant', test: 'ipctest' },
  },
  {
    id: 'ipc_dvmmap_pmem',
    category: 'ipc',
    label: 'dev_map/pmem 越权验真',
    cmdPreview: 'dvmmaptest; pmemtest',
    desc: '验证普通用户进程越权调用 dev_map/dev_ctl/devinfo 与固定 DMA 页被拒',
    action: { kind: 'invariant', test: 'dvmmap_pmem' },
  },

  // 故障与自愈
  {
    id: 'rec_kill_ext2',
    category: 'recovery',
    label: '强杀 ext2d (单卷自愈)',
    cmdPreview: 'kill <ext2d>',
    desc: '强杀 ext2d，验证无关卷零中断与 /mnt 异步事务重挂脏位自愈',
    tone: 'danger',
    action: { kind: 'kill', target: 'ext2d' },
  },
  {
    id: 'rec_kill_blk',
    category: 'recovery',
    label: '强杀块驱动 (DMA 静默)',
    cmdPreview: 'kill <virtio_diskd>',
    desc: '强杀 virtio_diskd，验证双架构 HAL DMA 静默回读与透明恢复',
    tone: 'danger',
    action: { kind: 'kill', target: 'virtio_diskd' },
  },
  {
    id: 'rec_kill_timerd',
    category: 'recovery',
    label: '强杀 timerd (0-tick 自愈)',
    cmdPreview: 'kill <timerd>',
    desc: '强杀叶子定时器服务 timerd，验证 0-tick 瞬时重启与截止期重装',
    tone: 'danger',
    action: { kind: 'kill', target: 'timerd' },
  },
  {
    id: 'rec_kill_init',
    category: 'recovery',
    label: '试杀 PID 1 (内核防杀)',
    cmdPreview: 'kill 1',
    desc: '验证内核 kkill() 显式拒绝终止监管根进程 init',
    action: { kind: 'kill', target: 'init' },
  },
  {
    id: 'rec_kill_procd',
    category: 'recovery',
    label: '试杀 procd (TCB 防杀)',
    cmdPreview: 'kill <procd>',
    desc: '验证内核 kkill() 显式拒绝终止持有 SYSCALL_MASK_PM 的用户态 TCB procd',
    action: { kind: 'kill', target: 'procd' },
  },
  {
    id: 'rec_avalanche',
    category: 'recovery',
    label: '全 8 服务雪崩自愈',
    cmdPreview: 'kill <all 8 daemons>',
    desc: '一条命令同时终止全部 8 个可重启守护服务，验证 init + procd 幸存并全员拉起',
    tone: 'danger',
    action: { kind: 'avalanche' },
  },
  {
    id: 'rec_svcrecover',
    category: 'recovery',
    label: '全服务自愈回归套件',
    cmdPreview: 'svcrecovertest',
    desc: '运行全 8 可重启服务（含 timerd）崩溃自愈与多波次雪崩回归（约 24s）',
    action: { kind: 'invariant', test: 'svcrecovertest' },
  },
  {
    id: 'rec_vfsrecover',
    category: 'recovery',
    label: 'vfsd 在途崩溃恢复',
    cmdPreview: 'vfsrecovertest',
    desc: '验证 vfsd 重建、单调 Epoch 隔离与在途调用清理',
    action: { kind: 'exec', command: 'vfsrecovertest', timeoutMs: 60000 },
  },

  // 性能与回归
  {
    id: 'ben_ext2',
    category: 'bench',
    label: 'ext2 读写基准',
    cmdPreview: 'vfsbench /mnt/b.tmp 3 256',
    desc: '实测 ext2 3×256 KiB 顺序读写并叠加结果至视图 03',
    tone: 'accent',
    action: { kind: 'bench', volume: 'ext2' },
  },
  {
    id: 'ben_xv6',
    category: 'bench',
    label: 'xv6fs 读写基准',
    cmdPreview: 'vfsbench /bench.tmp 3 128',
    desc: '实测根卷 xv6fs 3×128 KiB 顺序读写并叠加结果至视图 03',
    action: { kind: 'bench', volume: 'xv6' },
  },
  {
    id: 'ben_fat32',
    category: 'bench',
    label: 'FAT32 读写基准',
    cmdPreview: 'vfsbench /fat/b.tmp 3 256',
    desc: '实测 FAT32 3×256 KiB 顺序读写并叠加结果至视图 03',
    action: { kind: 'bench', volume: 'fat32' },
  },
  {
    id: 'ben_usertests',
    category: 'bench',
    label: 'POSIX 快速综合回归',
    cmdPreview: 'usertests -q',
    desc: '运行完整 POSIX 语义快速回归（约 15–40s）',
    action: { kind: 'exec', command: 'usertests -q', timeoutMs: 180000 },
  },
  {
    id: 'ben_forktest',
    category: 'bench',
    label: '多进程 Fork 压测',
    cmdPreview: 'forktest',
    desc: '高并发 COW fork() 与回收压测',
    action: { kind: 'exec', command: 'forktest', timeoutMs: 45000 },
  },
];

interface TerminalPaneProps {
  snapshot: SessionSnapshot | null;
  arch: Arch;
  wsConnected: boolean;
  onUserStdin: (data: string) => void;
  onQuickAction: (action: QuickCommandAction) => void;
  onReset: () => void;
}

// Colorize complete notable lines cleanly without holding interactive echo.
function colorizeCompleteLine(line: string): string {
  if (/init:\s+restarted\s+/.test(line)) {
    return `\x1b[1;38;2;251;146;60m${line}\x1b[0m`;
  }
  if (/crash loop detected|failed to restart/.test(line)) {
    return `\x1b[1;38;2;248;113;113m${line}\x1b[0m`;
  }
  if (
    /ALL_OK|ALL IPC TESTS PASSED|clean \(\d+ repaired\)|mount:\s+(ext2|fat32)/.test(
      line
    )
  ) {
    return `\x1b[38;2;74;222;128m${line}\x1b[0m`;
  }
  if (/^vfsbench:\s+(write|read)/.test(line)) {
    return `\x1b[38;2;253;224;71m${line}\x1b[0m`;
  }
  if (
    /^(init: starting sh|xv6 kernel is booting|hart \d starting|PID\s+PPID\s+ROLE)/.test(
      line
    )
  ) {
    return `\x1b[38;2;168;166;158m${line}\x1b[0m`;
  }
  return line;
}

// Structured log prefixes held briefly (18 ms) so fragmented PTY writes still colorize.
const COALESCE_PREFIX_RE =
  /^(?:\$\s*)?(?:init:|vfsbench:|fsck:|mount:|===|svcrecovertest|fscktest|dvmmaptest|pmemtest)/;

export const TerminalPane = forwardRef<TerminalPaneHandle, TerminalPaneProps>(
  function TerminalPane(
    { snapshot, arch, wsConnected, onUserStdin, onQuickAction, onReset },
    ref
  ) {
    const [paletteOpen, setPaletteOpen] = useState(false);
    const [activeCat, setActiveCat] = useState<CommandCategoryId>('system');

    const containerRef = useRef<HTMLDivElement | null>(null);
    const termRef = useRef<Terminal | null>(null);
    const fitRef = useRef<FitAddon | null>(null);
    const pendingLineRef = useRef('');
    const flushTimerRef = useRef<number | null>(null);
    // Latest-ref lets onData call fresh stdin handlers without remounting xterm.
    const stdinCallbackRef = useRef(onUserStdin);
    stdinCallbackRef.current = onUserStdin;

    useEffect(() => {
      const el = containerRef.current;
      if (!el) return;

      const term = new Terminal({
        convertEol: true,
        cursorBlink: true,
        cursorStyle: 'block',
        fontFamily:
          "'JetBrains Mono', 'Fira Code', ui-monospace, SFMono-Regular, Menlo, monospace",
        fontSize: 12.5,
        lineHeight: 1.42,
        scrollback: 2500,
        theme: {
          background: '#1A1A18',
          foreground: '#E7E5DF',
          cursor: '#EA580C',
          cursorAccent: '#1A1A18',
          selectionBackground: 'rgba(234, 88, 12, 0.35)',
          black: '#1A1A18',
          red: '#F87171',
          green: '#4ADE80',
          yellow: '#FBBF24',
          blue: '#60A5FA',
          magenta: '#C084FC',
          cyan: '#2DD4BF',
          white: '#E7E5DF',
        },
      });
      const fit = new FitAddon();
      term.loadAddon(fit);
      term.open(el);

      const safeFit = () => {
        try {
          const dims = fit.proposeDimensions();
          if (dims && dims.cols > 12 && dims.rows > 4) {
            // Keep a 1-column safety margin so long wrapped lines never touch the scrollbar
            term.resize(Math.max(12, dims.cols - 1), dims.rows);
          }
        } catch {
          // ignore resize during unmount
        }
      };

      safeFit();
      const rafId = window.requestAnimationFrame(safeFit);
      void document.fonts?.ready.then(safeFit);

      const disp = term.onData((data) => {
        stdinCallbackRef.current(data);
      });

      const ro = new ResizeObserver(safeFit);
      ro.observe(el);

      termRef.current = term;
      fitRef.current = fit;

      return () => {
        if (flushTimerRef.current !== null) {
          window.clearTimeout(flushTimerRef.current);
          flushTimerRef.current = null;
        }
        window.cancelAnimationFrame(rafId);
        ro.disconnect();
        disp.dispose();
        term.dispose();
        termRef.current = null;
        fitRef.current = null;
      };
    }, []);

    // Imperative PTY bridge bypasses React reconciliation for high-throughput serial output.
    useImperativeHandle(ref, () => ({
      write(chunk: string) {
        const term = termRef.current;
        if (!term || !chunk) return;
        if (flushTimerRef.current !== null) {
          window.clearTimeout(flushTimerRef.current);
          flushTimerRef.current = null;
        }

        const combined = pendingLineRef.current + chunk;
        pendingLineRef.current = '';

        const parts = combined.split('\n');
        const tail = parts.pop() ?? '';

        if (parts.length > 0) {
          const colored = parts.map(colorizeCompleteLine).join('\n') + '\n';
          term.write(colored);
        }

        // Hold structured tails briefly; flush unknown tails (like prompts) immediately.
        if (tail.length > 0) {
          if (COALESCE_PREFIX_RE.test(tail)) {
            pendingLineRef.current = tail;
            flushTimerRef.current = window.setTimeout(() => {
              flushTimerRef.current = null;
              if (pendingLineRef.current) {
                termRef.current?.write(pendingLineRef.current);
                pendingLineRef.current = '';
              }
            }, 18);
          } else {
            term.write(tail);
          }
        }
      },
      reset(banner?: string) {
        const term = termRef.current;
        if (!term) return;
        if (flushTimerRef.current !== null) {
          window.clearTimeout(flushTimerRef.current);
          flushTimerRef.current = null;
        }
        pendingLineRef.current = '';
        term.reset();
        if (banner) {
          term.writeln(`\x1b[38;2;140;138;130m${banner}\x1b[0m`);
        }
      },
    }));

    const profile = ARCH_PROFILES[arch];
    const bootLabel =
      snapshot?.bootMs !== null && snapshot?.bootMs !== undefined
        ? `${(snapshot.bootMs / 1000).toFixed(2)}s`
        : '启动中…';
    const busy = Boolean(snapshot?.busy);
    const ready = Boolean(snapshot?.ready);
    // Console-path fusion blocks all commands until RESET; avalanche needs zero fused daemons.
    const consoleFused =
      snapshot?.services.vfsd?.status === 'fused' ||
      snapshot?.services.consoled?.status === 'fused' ||
      snapshot?.services.uartd?.status === 'fused';
    const anyFused = snapshot
      ? Object.values(snapshot.services).some((s) => s.status === 'fused')
      : false;

    const visibleCommands = QUICK_COMMANDS.filter((c) => c.category === activeCat);

    const resolveCmdPreview = (item: QuickCommandItem): string => {
      if (item.action.kind === 'kill') {
        const pid = snapshot?.services[item.action.target]?.pid;
        return pid ? `kill ${pid}` : item.cmdPreview;
      }
      return item.cmdPreview;
    };

    const isItemDisabled = (item: QuickCommandItem): boolean => {
      if (!ready || busy || consoleFused) return true;
      if (item.action.kind === 'avalanche' && anyFused) return true;
      if (
        item.action.kind === 'kill' &&
        snapshot?.services[item.action.target]?.status === 'fused'
      ) {
        return true;
      }
      return false;
    };

    return (
      <section className="mod-b" aria-label="QEMU 实时串口终端">
        <div className="term-header">
          <div className="term-title-group">
            <span className="term-title">QEMU 实时串口终端</span>
            <button
              type="button"
              className={`term-palette-btn ${paletteOpen ? 'active' : ''}`}
              onClick={() => setPaletteOpen((v) => !v)}
              title="展开/收起按功能分类的实机快捷指令集"
            >
              <span>⌘</span>
              <span>{paletteOpen ? '收起指令集' : `指令集 (${QUICK_COMMANDS.length})`}</span>
            </button>
          </div>
          <div className="term-meta">
            {busy && snapshot?.busyLabel && (
              <span
                style={{
                  color: '#fdba74',
                  maxWidth: 180,
                  overflow: 'hidden',
                  textOverflow: 'ellipsis',
                  whiteSpace: 'nowrap',
                }}
                title={snapshot.busyLabel}
              >
                {snapshot.busyLabel}
              </span>
            )}
            <span
              className={`term-led ${busy || !wsConnected ? 'busy' : ''}`}
              title={wsConnected ? (busy ? snapshot?.busyLabel ?? '执行中' : '已连接实机') : '重连中'}
            />
            <span>
              {profile.shortLabel} · SMP {snapshot?.cpus ?? 3} · {bootLabel}
            </span>
          </div>
        </div>

        <div className="term-body">
          <div className="term-canvas-host" ref={containerRef} />
        </div>

        {/* Collapsible Categorized Quick-Command Palette */}
        {paletteOpen && (
          <div className="term-cmd-drawer" role="region" aria-label="终端分类快捷指令集">
            <div className="term-cmd-tabs" role="tablist" aria-label="指令分类">
              {COMMAND_CATEGORIES.map((cat) => (
                <button
                  key={cat.id}
                  type="button"
                  role="tab"
                  aria-selected={activeCat === cat.id}
                  className={`term-cmd-tab ${activeCat === cat.id ? 'active' : ''}`}
                  onClick={() => setActiveCat(cat.id)}
                >
                  {cat.label}
                </button>
              ))}
              <button
                type="button"
                className="term-cmd-close"
                onClick={() => setPaletteOpen(false)}
                title="收起快捷指令面板"
              >
                ▾
              </button>
            </div>

            <div className="term-cmd-grid">
              {visibleCommands.map((item) => {
                const disabled = isItemDisabled(item);
                const cmdText = resolveCmdPreview(item);
                return (
                  <button
                    key={item.id}
                    type="button"
                    className={`term-cmd-chip ${item.tone ?? 'default'}`}
                    disabled={disabled}
                    title={
                      consoleFused
                        ? '终端核心服务已熔断，请先点击 RESET 恢复'
                        : `${item.desc}（实机执行：${cmdText}）`
                    }
                    onClick={() => onQuickAction(item.action)}
                  >
                    <span className="term-cmd-label">{item.label}</span>
                    <code className="term-cmd-code">$ {cmdText}</code>
                  </button>
                );
              })}
            </div>
          </div>
        )}

        <div className="term-footer">
          <div className="term-keycaps">
            <button
              type="button"
              className={`keycap palette-trigger ${paletteOpen ? 'active' : ''}`}
              onClick={() => setPaletteOpen((v) => !v)}
              title="展开/收起按系统、存储、IPC、自愈、性能分类的快捷指令集"
            >
              ⌘ 快捷指令 {paletteOpen ? '▾' : '▴'}
            </button>
            <button
              type="button"
              className="keycap"
              disabled={!ready || busy || consoleFused}
              onClick={() => onQuickAction({ kind: 'mount_all' })}
              title={consoleFused ? '终端核心服务已熔断，请点击 RESET 恢复' : '挂载 /mnt (ext2) 与 /fat (FAT32)'}
            >
              mount 三卷
            </button>
            <button
              type="button"
              className="keycap"
              disabled={!ready || busy || consoleFused}
              onClick={() => onQuickAction({ kind: 'ctrl_p' })}
              title={consoleFused ? '终端核心服务已熔断，请点击 RESET 恢复' : '执行用户态 ps 查询 procd 与 init 服务目录'}
            >
              ps
            </button>
          </div>
          {/* Only lock RESET during an active cold boot to avoid overlapping spawns */}
          <button
            type="button"
            className="keycap reset"
            disabled={busy && Boolean(snapshot?.busyLabel?.startsWith('启动'))}
            onClick={onReset}
            title="冷重启干净的临时磁盘副本"
          >
            RESET
          </button>
        </div>
      </section>
    );
  }
);
