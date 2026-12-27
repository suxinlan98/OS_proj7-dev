// SPDX-License-Identifier: BSD-2-Clause
// Bespoke Braun-Instrument inline SVG schematics for each Interactive Guided Tour step.
// Keeps every diagram crisp, legible, and free of text overlap at 320x154 viewBox.

import type { Arch } from '../../shared/protocol';
import type { GuideDiagramId } from '../scenarios/guide';

interface GuideDiagramProps {
  id: GuideDiagramId;
  arch: Arch;
}

// All 8 schematics share a 320x154 viewBox (10-12px margin) and gd-arr-* marker IDs
// to avoid colliding with TopologyGraph's SVG defs; orange=IPC, green=CAP_N, red=blocked.
export function GuideDiagram({ id, arch }: GuideDiagramProps) {
  const isRv = arch === 'riscv';

  switch (id) {
    case 'dag_topo':
      return (
        <svg viewBox="0 0 320 154" className="guide-svg" role="img" aria-label="四层 DAG 与 EIPC_TOPO 单向调用示意图">
          <defs>
            <marker id="gd-arr-orange" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="5.5" markerHeight="5.5" orient="auto">
              <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#EA580C" />
            </marker>
            <marker id="gd-arr-green" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="5.5" markerHeight="5.5" orient="auto">
              <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#15803D" />
            </marker>
            <marker id="gd-arr-red" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="5.5" markerHeight="5.5" orient="auto">
              <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#DC2626" />
            </marker>
          </defs>

          {/* 4 Tiers covering 0 -> 105 -> 110 -> 120 -> 130/135 */}
          <rect x="14" y="10" width="150" height="24" rx="5" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="22" y="25.5" fontSize="9.5" fontWeight="700" fill="#1A1A18">Tier 0</text>
          <text x="60" y="25.5" fontSize="9" fill="#585751">sh / init (9服务监管)</text>

          <rect x="14" y="44" width="150" height="24" rx="5" fill="#FFFFFF" stroke="#EA580C" strokeWidth="1.2" />
          <text x="22" y="59.5" fontSize="9.5" fontWeight="700" fill="#EA580C">T105/110</text>
          <text x="76" y="59.5" fontSize="9" fill="#1A1A18">procd → vfsd</text>

          <rect x="14" y="78" width="150" height="24" rx="5" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="22" y="93.5" fontSize="9.5" fontWeight="700" fill="#1A1A18">Tier 120</text>
          <text x="72" y="93.5" fontSize="9" fill="#585751">3×FS / consoled</text>

          <rect x="14" y="112" width="150" height="24" rx="5" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="22" y="127.5" fontSize="9.5" fontWeight="700" fill="#1A1A18">T130/135</text>
          <text x="74" y="127.5" fontSize="9" fill="#585751">blk / uart / timerd</text>

          {/* Downward allowed sync IPC */}
          <path d="M 184 18 L 184 126" stroke="#EA580C" strokeWidth="2.2" markerEnd="url(#gd-arr-orange)" />
          <rect x="169" y="56" width="30" height="26" rx="4" fill="#FFF3EB" stroke="#F3A67C" />
          <text x="184" y="67.5" textAnchor="middle" fontSize="8.5" fontWeight="700" fill="#C2410C">同步</text>
          <text x="184" y="77.5" textAnchor="middle" fontSize="8.5" fontWeight="700" fill="#C2410C">下行</text>

          {/* Blocked upward sync IPC */}
          <path d="M 232 126 L 232 22" stroke="#DC2626" strokeWidth="1.6" strokeDasharray="3 3" markerEnd="url(#gd-arr-red)" />
          <circle cx="232" cy="70" r="9" fill="#FEF2F2" stroke="#DC2626" strokeWidth="1.5" />
          <text x="232" y="73.5" textAnchor="middle" fontSize="10" fontWeight="700" fill="#DC2626">✕</text>
          <text x="232" y="146" textAnchor="middle" fontSize="8.5" fontWeight="700" fill="#DC2626">EIPC_TOPO</text>

          {/* Allowed upward CAP_N async notify */}
          <path d="M 284 126 L 284 22" stroke="#15803D" strokeWidth="1.8" strokeDasharray="4 3" markerEnd="url(#gd-arr-green)" />
          <rect x="262" y="56" width="44" height="26" rx="4" fill="#ECFDF3" stroke="#86EFAC" />
          <text x="284" y="67.5" textAnchor="middle" fontSize="8.5" fontWeight="700" fill="#15803D">CAP_N</text>
          <text x="284" y="77.5" textAnchor="middle" fontSize="8" fill="#15803D">异步 ↑</text>

          <text x="184" y="146" textAnchor="middle" fontSize="8.5" fill="#C2410C">放行</text>
          <text x="284" y="146" textAnchor="middle" fontSize="8.5" fill="#15803D">非阻塞</text>
        </svg>
      );

    case 'badge_volumes':
      return (
        <svg viewBox="0 0 320 154" className="guide-svg" role="img" aria-label="三卷文件系统与内核盖戳 Badge 分区隔离示意图">
          <defs>
            <marker id="gd-arr-ink" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="5" markerHeight="5" orient="auto">
              <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="#585751" />
            </marker>
          </defs>

          {/* Three FS processes */}
          <rect x="14" y="10" width="88" height="32" rx="6" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="58" y="24" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="10" fontWeight="700" fill="#1A1A18">xv6fsd</text>
          <text x="58" y="36" textAnchor="middle" fontSize="8.5" fill="#6B6962">根卷 / · WAL</text>

          <rect x="116" y="10" width="88" height="32" rx="6" fill="#FFF7F2" stroke="#EA580C" strokeWidth="1.2" />
          <text x="160" y="24" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="10" fontWeight="700" fill="#C2410C">ext2d</text>
          <text x="160" y="36" textAnchor="middle" fontSize="8.5" fill="#6B6962">/mnt · s_state</text>

          <rect x="218" y="10" width="88" height="32" rx="6" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="262" y="24" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="10" fontWeight="700" fill="#1A1A18">fat32d</text>
          <text x="262" y="36" textAnchor="middle" fontSize="8.5" fill="#6B6962">/fat · LFN</text>

          {/* Lines & Kernel-Stamped Badges */}
          <path d="M 58 42 L 58 92" stroke="#585751" strokeWidth="1.4" markerEnd="url(#gd-arr-ink)" />
          <path d="M 160 42 L 160 92" stroke="#EA580C" strokeWidth="1.6" markerEnd="url(#gd-arr-ink)" />
          <path d="M 262 42 L 262 92" stroke="#585751" strokeWidth="1.4" markerEnd="url(#gd-arr-ink)" />

          <rect x="20" y="56" width="76" height="20" rx="10" fill="#1A1A18" />
          <text x="58" y="69" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.2" fontWeight="700" fill="#F5F4EF">Slice: XV6</text>

          <rect x="122" y="56" width="76" height="20" rx="10" fill="#EA580C" />
          <text x="160" y="69" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.2" fontWeight="700" fill="#FFFFFF">Slice: EXT2</text>

          <rect x="224" y="56" width="76" height="20" rx="10" fill="#1A1A18" />
          <text x="262" y="69" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.2" fontWeight="700" fill="#F5F4EF">Slice: FAT32</text>

          {/* Shared block driver with hard partition slices */}
          <rect x="14" y="96" width="292" height="48" rx="7" fill="#F2F1EC" stroke="#B8B5AC" />
          <text x="160" y="111" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="9.2" fontWeight="700" fill="#1A1A18">
            virtio_diskd · 64b BLK_SLICE_BADGE 硬切片裁剪
          </text>
          <rect x="24" y="118" width="84" height="19" rx="4" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="66" y="130.5" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fill="#4C4B45">分区 1 (xv6)</text>
          <rect x="118" y="118" width="84" height="19" rx="4" fill="#FFF3EB" stroke="#F3A67C" />
          <text x="160" y="130.5" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fontWeight="700" fill="#C2410C">分区 2 (ext2)</text>
          <rect x="212" y="118" width="84" height="19" rx="4" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="254" y="130.5" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fill="#4C4B45">分区 3 (FAT32)</text>
        </svg>
      );

    case 'ext2_isolation':
      return (
        <svg viewBox="0 0 320 154" className="guide-svg" role="img" aria-label="ext2d 单服务故障隔离与自动自愈示意图">
          {/* Left: Blast radius */}
          <rect x="12" y="12" width="136" height="60" rx="7" fill="#FEF2F2" stroke="#FCA5A5" />
          <text x="22" y="29" fontFamily="var(--font-mono)" fontSize="10" fontWeight="700" fill="#DC2626">⚡ kill ext2d</text>
          <text x="22" y="45" fontSize="9" fill="#7F1D1D">唯一 CAP_R 关闭</text>
          <text x="22" y="59" fontSize="9" fill="#7F1D1D">即时返回 EIPC_DEAD</text>

          {/* Right: Unrelated volume stays green */}
          <rect x="168" y="12" width="140" height="60" rx="7" fill="#ECFDF3" stroke="#86EFAC" />
          <text x="178" y="29" fontFamily="var(--font-mono)" fontSize="10" fontWeight="700" fill="#15803D">✓ fat32d &amp; xv6fsd</text>
          <text x="178" y="45" fontSize="9" fill="#166534">独立地址空间 · 独立缓存</text>
          <text x="178" y="59" fontSize="9" fontWeight="700" fill="#15803D">/fat 读写全程零中断</text>

          {/* Bottom: 3-step self-healing chain */}
          <rect x="12" y="88" width="90" height="52" rx="6" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="57" y="105" textAnchor="middle" fontSize="9.5" fontWeight="700" fill="#1A1A18">1. init 原位拉起</text>
          <text x="57" y="120" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fill="#EA580C">新 PID 接管端点</text>
          <text x="57" y="133" textAnchor="middle" fontSize="8" fill="#6B6962">重启代次 +1</text>

          <text x="109" y="117" textAnchor="middle" fontSize="12" fontWeight="700" fill="#EA580C">→</text>

          <rect x="116" y="88" width="90" height="52" rx="6" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="161" y="105" textAnchor="middle" fontSize="9.5" fontWeight="700" fill="#1A1A18">2. vfsd 自动重挂</text>
          <text x="161" y="120" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fill="#0F766E">原位重建 /mnt</text>
          <text x="161" y="133" textAnchor="middle" fontSize="8" fill="#6B6962">旧会话 FD 失效</text>

          <text x="213" y="117" textAnchor="middle" fontSize="12" fontWeight="700" fill="#15803D">→</text>

          <rect x="220" y="88" width="88" height="52" rx="6" fill="#ECFDF3" stroke="#86EFAC" />
          <text x="264" y="105" textAnchor="middle" fontSize="9.5" fontWeight="700" fill="#15803D">3. 脏位 fsck 自愈</text>
          <text x="264" y="120" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fill="#166534">s_state 校验修复</text>
          <text x="264" y="133" textAnchor="middle" fontSize="8" fill="#15803D">数据一字不差 ✓</text>
        </svg>
      );

    case 'dma_quiesce':
      return (
        <svg viewBox="0 0 320 154" className="guide-svg" role="img" aria-label="无 IOMMU 双架构硬件 DMA 静默回读门禁示意图">
          {/* Top banner */}
          <rect x="12" y="10" width="296" height="24" rx="5" fill="#1A1A18" />
          <text x="160" y="25.5" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="9.5" fontWeight="700" fill="#4ADE80">
            {isRv ? 'RV64 HAL: 写 VirtIO-MMIO Status=0 + 回读确认' : 'LA64 HAL: 清 PCI Bus Master=0 + 回读确认'}
          </text>

          {/* 4-step safety gate */}
          <rect x="12" y="48" width="66" height="56" rx="6" fill="#FEF2F2" stroke="#FCA5A5" />
          <text x="45" y="65" textAnchor="middle" fontSize="9" fontWeight="700" fill="#DC2626">1. 驱动退出</text>
          <text x="45" y="80" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8" fill="#7F1D1D">kexit()</text>
          <text x="45" y="94" textAnchor="middle" fontSize="8" fill="#7F1D1D">先锁定回收</text>

          <text x="84" y="79" textAnchor="middle" fontSize="11" fontWeight="700" fill="#EA580C">→</text>

          <rect x="90" y="48" width="76" height="56" rx="6" fill="#FFF7F2" stroke="#EA580C" strokeWidth="1.3" />
          <text x="128" y="65" textAnchor="middle" fontSize="9" fontWeight="700" fill="#C2410C">2. 硬件停机</text>
          <text x="128" y="80" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8" fill="#9A3412">
            {isRv ? 'Status = 0' : 'BM 位 = 0'}
          </text>
          <text x="128" y="94" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8" fill="#9A3412">io_fence()</text>

          <text x="172" y="79" textAnchor="middle" fontSize="11" fontWeight="700" fill="#0F766E">→</text>

          <rect x="178" y="48" width="64" height="56" rx="6" fill="#F0FDFA" stroke="#5EEAD4" />
          <text x="210" y="65" textAnchor="middle" fontSize="9" fontWeight="700" fill="#0F766E">3. 安全释放</text>
          <text x="210" y="80" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8" fill="#115E59">pmem 页</text>
          <text x="210" y="94" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8" fill="#115E59">IRQ / MMIO</text>

          <text x="248" y="79" textAnchor="middle" fontSize="11" fontWeight="700" fill="#15803D">→</text>

          <rect x="254" y="48" width="54" height="56" rx="6" fill="#ECFDF3" stroke="#86EFAC" />
          <text x="281" y="65" textAnchor="middle" fontSize="9" fontWeight="700" fill="#15803D">4. 上线</text>
          <text x="281" y="80" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8" fill="#166534">PING ✓</text>
          <text x="281" y="94" textAnchor="middle" fontSize="8" fill="#166534">三卷恢复</text>

          {/* Bottom rule note */}
          <rect x="12" y="116" width="296" height="28" rx="6" fill="#F4F3EE" stroke="#D4D2C9" />
          <text x="160" y="133.5" textAnchor="middle" fontSize="8.8" fill="#3F3E39">
            安全铁律：若硬件静默回读失败，内核在 claimed_devs 中永久熔断该设备
          </text>
        </svg>
      );

    case 'init_vfsd_boundary':
      return (
        <svg viewBox="0 0 320 154" className="guide-svg" role="img" aria-label="PID 1 内核防杀保护与 vfsd 代次 Epoch 重建示意图">
          {/* Top half: PID 1 Shield */}
          <rect x="12" y="10" width="296" height="58" rx="7" fill="#FFFFFF" stroke="#1A1A18" strokeWidth="1.2" />
          <rect x="20" y="21" width="56" height="36" rx="5" fill="#FEF2F2" stroke="#FCA5A5" />
          <text x="48" y="37" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="9.5" fontWeight="700" fill="#DC2626">kill 1</text>
          <text x="48" y="50" textAnchor="middle" fontSize="8" fill="#7F1D1D">尝试强杀</text>

          <path d="M 80 39 L 98 39" stroke="#DC2626" strokeWidth="1.6" />
          <circle cx="96" cy="39" r="7" fill="#FEF2F2" stroke="#DC2626" strokeWidth="1.4" />
          <text x="96" y="42.2" textAnchor="middle" fontSize="9" fontWeight="700" fill="#DC2626">✕</text>

          <rect x="110" y="21" width="190" height="36" rx="5" fill="#F4F3EE" stroke="#B8B5AC" />
          <text x="205" y="36" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.2" fontWeight="700" fill="#1A1A18">
            kkill(): initproc | PM → -1
          </text>
          <text x="205" y="49.5" textAnchor="middle" fontSize="8.2" fill="#15803D" fontWeight="700">
            init (PID 1) + procd 双 TCB 防杀 ✓
          </text>

          {/* Bottom half: vfsd Epoch Bump */}
          <rect x="12" y="78" width="296" height="66" rx="7" fill="#FFFBF7" stroke="#F3A67C" />
          <text x="22" y="95" fontSize="9.5" fontWeight="700" fill="#C2410C">vfsd 重建边界（有状态核心 · 诚实换代）</text>

          <rect x="22" y="103" width="78" height="31" rx="5" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="61" y="116" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fontWeight="700" fill="#1A1A18">旧 sh 退出</text>
          <text x="61" y="128" textAnchor="middle" fontSize="8" fill="#6B6962">EIPC_DEAD 退出</text>

          <text x="109" y="122" textAnchor="middle" fontSize="11" fontWeight="700" fill="#EA580C">→</text>

          <rect x="118" y="103" width="90" height="31" rx="5" fill="#FFF3EB" stroke="#EA580C" />
          <text x="163" y="116" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fontWeight="700" fill="#C2410C">Epoch + 1</text>
          <text x="163" y="128" textAnchor="middle" fontSize="8" fill="#9A3412">回收旧孤儿块</text>

          <text x="217" y="122" textAnchor="middle" fontSize="11" fontWeight="700" fill="#15803D">→</text>

          <rect x="226" y="103" width="72" height="31" rx="5" fill="#ECFDF3" stroke="#86EFAC" />
          <text x="262" y="116" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fontWeight="700" fill="#15803D">拉起新 sh</text>
          <text x="262" y="128" textAnchor="middle" fontSize="8" fill="#166534">恢复交互 ✓</text>
        </svg>
      );

    case 'ipc_lab_mechanisms':
      return (
        <svg viewBox="0 0 320 154" className="guide-svg" role="img" aria-label="IPC 安全攻防与 AsyncCall 并发管线对比示意图">
          {/* Left card: Security 3 checks */}
          <rect x="12" y="10" width="142" height="134" rx="7" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="22" y="27" fontSize="9.5" fontWeight="700" fill="#1A1A18">3 项安全边界实机攻防</text>

          <rect x="20" y="36" width="126" height="28" rx="5" fill="#FEF2F2" stroke="#FCA5A5" />
          <text x="28" y="48" fontFamily="var(--font-mono)" fontSize="8.5" fontWeight="700" fill="#DC2626">伪造 Badge</text>
          <text x="28" y="59" fontSize="8" fill="#7F1D1D">内核强制覆写为真实值</text>

          <rect x="20" y="70" width="126" height="28" rx="5" fill="#FEF2F2" stroke="#FCA5A5" />
          <text x="28" y="82" fontFamily="var(--font-mono)" fontSize="8.5" fontWeight="700" fill="#DC2626">逆向调用 (EIPC_TOPO)</text>
          <text x="28" y="93" fontSize="8" fill="#7F1D1D">内核返回 -7 即时拦截</text>

          <rect x="20" y="104" width="126" height="28" rx="5" fill="#FEF2F2" stroke="#FCA5A5" />
          <text x="28" y="116" fontFamily="var(--font-mono)" fontSize="8.5" fontWeight="700" fill="#DC2626">越权写 Grant 内存窗</text>
          <text x="28" y="127" fontSize="8" fill="#7F1D1D">拒写且回复后自动撤销</text>

          {/* Right card: Sync serial vs AsyncCall pipeline */}
          <rect x="164" y="10" width="144" height="134" rx="7" fill="#FFFFFF" stroke="#EA580C" strokeWidth="1.2" />
          <text x="174" y="27" fontSize="9.5" fontWeight="700" fill="#C2410C">AsyncCall 并发管线对比</text>

          <text x="174" y="46" fontSize="8.5" fill="#6B6962">同步串行 ipc_call (排队等):</text>
          <rect x="174" y="52" width="22" height="12" rx="2" fill="#A8A69E" />
          <rect x="198" y="52" width="22" height="12" rx="2" fill="#A8A69E" />
          <rect x="222" y="52" width="22" height="12" rx="2" fill="#A8A69E" />
          <rect x="246" y="52" width="22" height="12" rx="2" fill="#A8A69E" />
          <rect x="270" y="52" width="22" height="12" rx="2" fill="#A8A69E" />

          <text x="174" y="84" fontSize="8.5" fontWeight="700" fill="#15803D">非阻塞 ipc_acall (并发重叠):</text>
          <rect x="174" y="90" width="44" height="8" rx="2" fill="#22C55E" />
          <rect x="178" y="100" width="44" height="8" rx="2" fill="#16A34A" />
          <rect x="182" y="110" width="44" height="8" rx="2" fill="#15803D" />
          <rect x="186" y="120" width="44" height="8" rx="2" fill="#0F766E" />
          <text x="240" y="112" fontFamily="var(--font-mono)" fontSize="9" fontWeight="700" fill="#15803D">peak = 6</text>
          <text x="240" y="125" fontSize="8" fill="#585751">大幅缩短耗时</text>
        </svg>
      );

    case 'benchmark_tcb':
      return (
        <svg viewBox="0 0 320 154" className="guide-svg" role="img" aria-label="双架构性能优化与实时 ELF 体量检测示意图">
          {/* Top: Performance bars */}
          <rect x="12" y="10" width="296" height="72" rx="7" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="22" y="26" fontSize="9.5" fontWeight="700" fill="#1A1A18">相对重构起点端到端净提速（越短越快）</text>

          <text x="22" y="44" fontSize="8.5" fill="#6B6962">宏内核 c4efc2f</text>
          <rect x="104" y="35" width="186" height="11" rx="3" fill="#C7C5BC" />

          <text x="22" y="64" fontSize="8.5" fontWeight="700" fill="#15803D">纯微内核实测</text>
          <rect x="104" y="55" width="54" height="11" rx="3" fill="#22C55E" />
          <rect x="155" y="52" width="4" height="17" rx="1.5" fill="#EA580C" />
          <text x="168" y="64" fontFamily="var(--font-mono)" fontSize="9" fontWeight="700" fill="#15803D">快 2.7× – 6.3×</text>
          <text x="248" y="64" fontSize="8" fill="#EA580C">● 实机叠加</text>

          {/* Bottom: Live ELF & LOC reader */}
          <rect x="12" y="92" width="142" height="52" rx="7" fill="#1A1A18" />
          <text x="22" y="109" fontFamily="var(--font-mono)" fontSize="9" fontWeight="700" fill="#4ADE80">实读 ELF64 .text</text>
          <text x="22" y="124" fontSize="8.5" fill="#E7E5DF">直接解析 build/*/kernel</text>
          <text x="22" y="137" fontSize="8" fill="#A7A59D">9/9 禁用符号门禁 0 残留</text>

          <rect x="166" y="92" width="142" height="52" rx="7" fill="#F4F3EE" stroke="#D4D2C9" />
          <text x="176" y="109" fontFamily="var(--font-mono)" fontSize="9" fontWeight="700" fill="#1A1A18">4 大加速秘诀</text>
          <text x="176" y="124" fontSize="8.5" fill="#4C4B45">COW 虚存 · 本地核直移交</text>
          <text x="176" y="137" fontSize="8.5" fill="#4C4B45">128b 私有缓存 · 16K 批量 I/O</text>
        </svg>
      );

    case 'avalanche_fuse':
      return (
        <svg viewBox="0 0 320 154" className="guide-svg" role="img" aria-label="全 8 可重启服务雪崩按层重建与 5 秒窗熔断保护示意图">
          {/* Left: Survivors */}
          <rect x="12" y="12" width="102" height="62" rx="7" fill="#1A1A18" />
          <text x="63" y="29" textAnchor="middle" fontSize="9.2" fontWeight="700" fill="#4ADE80">雪崩幸存基石</text>
          <text x="63" y="44" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.6" fill="#F5F4EF">Kernel TCB</text>
          <text x="63" y="59" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.6" fill="#FDBA74">init + procd</text>

          <text x="126" y="46" textAnchor="middle" fontSize="13" fontWeight="700" fill="#EA580C">→</text>

          {/* Right: Bottom-up topological respawn */}
          <rect x="132" y="12" width="176" height="62" rx="7" fill="#ECFDF3" stroke="#86EFAC" />
          <text x="140" y="28" fontSize="9" fontWeight="700" fill="#15803D">init 异步探活按层拉起 8 服务</text>
          <text x="140" y="43" fontFamily="var(--font-mono)" fontSize="8.2" fill="#166534">1. T135/130: timerd + blk/uart</text>
          <text x="140" y="55" fontFamily="var(--font-mono)" fontSize="8.2" fill="#166534">2. T120: 3×FS + consoled</text>
          <text x="140" y="67" fontFamily="var(--font-mono)" fontSize="8.2" fill="#166534">3. T110: vfsd → 重启 sh ✓</text>

          {/* Bottom: Crash-loop circuit breaker */}
          <rect x="12" y="86" width="296" height="56" rx="7" fill="#FFFBF7" stroke="#F3A67C" />
          <text x="22" y="103" fontSize="9.5" fontWeight="700" fill="#C2410C">连杀熔断保护（防止坏服务无限重启拖垮 CPU）</text>
          <rect x="22" y="111" width="96" height="22" rx="4" fill="#FEF2F2" stroke="#FCA5A5" />
          <text x="70" y="125" textAnchor="middle" fontFamily="var(--font-mono)" fontSize="8.5" fill="#DC2626">5s 内连崩 &gt; 5 次</text>
          <text x="128" y="125" textAnchor="middle" fontSize="11" fontWeight="700" fill="#DC2626">→</text>
          <rect x="138" y="111" width="84" height="22" rx="4" fill="#FFFFFF" stroke="#D4D2C9" />
          <text x="180" y="125" textAnchor="middle" fontSize="8.5" fontWeight="700" fill="#1A1A18">关闭该服务端点</text>
          <text x="232" y="125" textAnchor="middle" fontSize="11" fontWeight="700" fill="#15803D">→</text>
          <rect x="242" y="111" width="56" height="22" rx="4" fill="#ECFDF3" stroke="#86EFAC" />
          <text x="270" y="125" textAnchor="middle" fontSize="8.5" fontWeight="700" fill="#15803D">其余照常</text>
        </svg>
      );
  }
}
