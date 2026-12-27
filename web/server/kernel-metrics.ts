// SPDX-License-Identifier: BSD-2-Clause
// Live kernel ELF64 (.text/.rodata/.data/.bss/.symtab) and src/kernel LOC inspector.
// Reads real on-disk compiled ELF binaries and source files with zero external tool dependency.

import fs from 'node:fs';
import path from 'node:path';
import { MONOLITHIC_BASELINE } from '../shared/catalog.js';
import type {
  Arch,
  KernelArchElfMetrics,
  KernelElfSymbolGate,
  KernelElfSymbolViolation,
  KernelMetrics,
  KernelSourceMetrics,
  KernelSourceSubsystemStat,
} from '../shared/protocol.js';

// ---- ELF64 Parser & Microkernel Symbol Gate ----

const ELF_MAGIC_0 = 0x7f;
const ELF_MAGIC_1 = 0x45; // 'E'
const ELF_MAGIC_2 = 0x4c; // 'L'
const ELF_MAGIC_3 = 0x46; // 'F'
const ELFCLASS64 = 2;
const ELFDATA2LSB = 1;
const SHT_SYMTAB = 2;
const SHN_UNDEF = 0;
const STT_SECTION = 3;
const STT_FILE = 4;

// Must stay strictly aligned with .github/scripts/check_repo.py ELF_FORBIDDEN_SYMBOL_RULES
const ELF_FORBIDDEN_SYMBOL_RULES: ReadonlyArray<{
  category: string;
  regex: RegExp;
}> = [
  { category: 'ext2 filesystem', regex: /^ext2_/ },
  { category: 'fat32 filesystem', regex: /^fat32_/ },
  { category: 'VFS layer', regex: /^vfs_/ },
  {
    category: 'xv6fs / inode / directory layer',
    regex:
      /^(?:fsinit|iinit|ialloc|iget|iput|ilock|iunlock|iunlockput|iupdate|itrunc|ireclaim|dirlookup|dirlink|namei|nameiparent|readi|writei|stati|balloc|bfree|bzero)$/,
  },
  {
    category: 'block cache / raw block layer',
    regex: /^(?:binit|bread|bwrite|brelse|bpin|bunpin|block_(?:read|write)_bytes)$/,
  },
  {
    category: 'WAL log layer',
    regex: /^(?:initlog|begin_op|end_op|log_write|recover_from_log|commit|install_trans)$/,
  },
  {
    category: 'virtio block/PCI driver',
    regex: /^(?:virtio_disk_|virtio_pci_|hal_disk_)/,
  },
  {
    category: 'UART / console driver',
    regex:
      /^(?:uartinit|uartintr|uartstart|uartputc|uartgetc|uart_rx_pending|uart_tx_pending|consoleinit|consoleintr|consoleread|consolewrite)$/,
  },
  {
    category: 'process manager / boot CPIO / upward IPC hooks',
    regex:
      /^(?:kfork|kwait|kfindpid|reparent|kexec|kexec_boot|procdump|sys_procdump|initramfsinit|initramfs_lookup|proc_hook_register|exec_bind|ipc_kcall|ipc_kcall_grant|ipc_kgrant)$/,
  },
];

// Early-boot and panic serial primitives exempted from the UART/console symbol ban.
const ELF_ALLOWED_SYMBOLS = new Set([
  'early_putc',
  'consputc',
  'uartputc_sync',
]);

function round1(n: number): number {
  const r = Math.round(n * 10) / 10;
  return Object.is(r, -0) ? 0 : r;
}

/**
 * Counts text lines matching Python `bytes.splitlines()` semantics
 * (consistent with historical c4efc2f / docs/benchmark.md LOC accounting).
 */
export function countTextLines(content: string): number {
  if (content.length === 0) return 0;
  let lines = 0;
  let i = 0;
  while (i < content.length) {
    const lf = content.indexOf('\n', i);
    lines++;
    if (lf === -1) break;
    i = lf + 1;
  }
  return lines;
}

// Bounds-check 64-bit ELF integers before narrowing from bigint to number.
function toSafeNumber(v: bigint, limit: number): number | null {
  if (v < 0n || v > BigInt(limit)) return null;
  return Number(v);
}

function readCString(buf: Buffer, tableStart: number, tableEnd: number, offset: number): string {
  const start = tableStart + offset;
  if (offset < 0 || start < tableStart || start >= tableEnd) return '';
  let end = start;
  while (end < tableEnd && buf[end] !== 0) end++;
  return buf.toString('utf8', start, end);
}

export interface ParsedKernelElf {
  textBytes: number;
  rodataBytes: number | null;
  dataBytes: number | null;
  bssBytes: number | null;
  symbolGate: KernelElfSymbolGate;
}

interface Elf64Section {
  nameOffset: number;
  type: number;
  offset: number;
  size: number;
  link: number;
  entsize: number;
}

/**
 * Parses an ELF64 little-endian kernel binary directly from memory and evaluates
 * the 9 forbidden residual FS/driver/PM/CPIO/hook symbol rules from check_repo.py.
 */
export function parseKernelElfBuffer(buf: Buffer): ParsedKernelElf {
  if (buf.length < 64) {
    throw new Error('ELF file too small (< 64 bytes)');
  }
  if (
    buf[0] !== ELF_MAGIC_0 ||
    buf[1] !== ELF_MAGIC_1 ||
    buf[2] !== ELF_MAGIC_2 ||
    buf[3] !== ELF_MAGIC_3
  ) {
    throw new Error('Invalid ELF magic header');
  }
  if (buf[4] !== ELFCLASS64) {
    throw new Error(`Unsupported ELF class: ${buf[4]} (expected ELFCLASS64)`);
  }
  if (buf[5] !== ELFDATA2LSB) {
    throw new Error(`Unsupported ELF endianness: ${buf[5]} (expected little-endian)`);
  }

  const shoff = toSafeNumber(buf.readBigUInt64LE(40), buf.length);
  const shentsize = buf.readUInt16LE(58);
  const shnum = buf.readUInt16LE(60);
  const shstrndx = buf.readUInt16LE(62);

  if (shoff === null || shnum === 0 || shentsize < 64) {
    throw new Error('Invalid ELF section header table metadata');
  }
  const shTableBytes = shnum * shentsize;
  if (shoff > buf.length || shTableBytes > buf.length - shoff) {
    throw new Error('ELF section header table exceeds file length');
  }
  if (shstrndx >= shnum) {
    throw new Error(`Invalid e_shstrndx ${shstrndx} (shnum=${shnum})`);
  }

  const sections: Elf64Section[] = [];
  for (let i = 0; i < shnum; i++) {
    const base = shoff + i * shentsize;
    const nameOffset = buf.readUInt32LE(base);
    const type = buf.readUInt32LE(base + 4);
    // For SHT_NOBITS (.bss), sh_size is virtual size and may exceed file length.
    const rawOffset = toSafeNumber(buf.readBigUInt64LE(base + 24), Number.MAX_SAFE_INTEGER);
    const rawSize = toSafeNumber(buf.readBigUInt64LE(base + 32), Number.MAX_SAFE_INTEGER);
    const link = buf.readUInt32LE(base + 40);
    const rawEntsize = toSafeNumber(buf.readBigUInt64LE(base + 56), Number.MAX_SAFE_INTEGER);
    if (rawOffset === null || rawSize === null || rawEntsize === null) {
      throw new Error(`Section ${i} header integer overflow`);
    }
    sections.push({
      nameOffset,
      type,
      offset: rawOffset,
      size: rawSize,
      link,
      entsize: rawEntsize,
    });
  }

  const shstr = sections[shstrndx];
  if (shstr.offset > buf.length || shstr.size > buf.length - shstr.offset) {
    throw new Error('ELF .shstrtab exceeds file length');
  }
  const shstrStart = shstr.offset;
  const shstrEnd = shstr.offset + shstr.size;

  let textBytes: number | null = null;
  let rodataBytes: number | null = null;
  let dataBytes: number | null = null;
  let bssBytes: number | null = null;
  let symtab: Elf64Section | null = null;

  for (const sec of sections) {
    const name = readCString(buf, shstrStart, shstrEnd, sec.nameOffset);
    if (name === '.text') textBytes = sec.size;
    else if (name === '.rodata') rodataBytes = sec.size;
    else if (name === '.data') dataBytes = sec.size;
    else if (name === '.bss') bssBytes = sec.size;

    if (sec.type === SHT_SYMTAB && !symtab) {
      symtab = sec;
    }
  }

  if (textBytes === null) {
    throw new Error('ELF binary is missing .text section');
  }

  // Stripped ELFs leave rulesChecked at 0 so the symbol gate fails closed.
  const definedSymbols = new Set<string>();
  let rulesChecked = 0;

  if (symtab) {
    if (symtab.entsize < 24) {
      throw new Error(`Invalid .symtab sh_entsize=${symtab.entsize}`);
    }
    if (symtab.offset > buf.length || symtab.size > buf.length - symtab.offset) {
      throw new Error('ELF .symtab exceeds file length');
    }
    if (symtab.link >= sections.length) {
      throw new Error(`Invalid .symtab sh_link=${symtab.link}`);
    }
    const strtab = sections[symtab.link];
    if (strtab.offset > buf.length || strtab.size > buf.length - strtab.offset) {
      throw new Error('ELF .strtab exceeds file length');
    }
    const strStart = strtab.offset;
    const strEnd = strtab.offset + strtab.size;
    const count = Math.floor(symtab.size / symtab.entsize);

    for (let i = 0; i < count; i++) {
      const symOff = symtab.offset + i * symtab.entsize;
      const stName = buf.readUInt32LE(symOff);
      const stInfo = buf[symOff + 4];
      const stShndx = buf.readUInt16LE(symOff + 6);
      const stType = stInfo & 0x0f;
      // Skip undefined refs, section/file metadata, and arch mapping symbols ($x/$d).
      if (stShndx === SHN_UNDEF || stType === STT_SECTION || stType === STT_FILE) {
        continue;
      }
      const name = readCString(buf, strStart, strEnd, stName);
      if (!name || name.startsWith('$')) continue;
      definedSymbols.add(name);
    }
    rulesChecked = ELF_FORBIDDEN_SYMBOL_RULES.length;
  }

  const violations: KernelElfSymbolViolation[] = [];
  for (const sym of Array.from(definedSymbols).sort()) {
    if (ELF_ALLOWED_SYMBOLS.has(sym)) continue;
    for (const rule of ELF_FORBIDDEN_SYMBOL_RULES) {
      if (rule.regex.test(sym)) {
        violations.push({ category: rule.category, symbol: sym });
        break;
      }
    }
  }

  return {
    textBytes,
    rodataBytes,
    dataBytes,
    bssBytes,
    symbolGate: {
      rulesChecked,
      rulesTotal: ELF_FORBIDDEN_SYMBOL_RULES.length,
      definedSymbols: definedSymbols.size,
      violations,
      passed: rulesChecked === ELF_FORBIDDEN_SYMBOL_RULES.length && violations.length === 0,
    },
  };
}

export function readKernelArchElfMetrics(repoRoot: string, arch: Arch): KernelArchElfMetrics {
  const relPath = path.posix.join('build', arch, 'kernel', 'kernel');
  const absPath = path.join(repoRoot, 'build', arch, 'kernel', 'kernel');
  const baselineTextBytes = MONOLITHIC_BASELINE.textBytes[arch];

  const emptyGate: KernelElfSymbolGate = {
    rulesChecked: 0,
    rulesTotal: ELF_FORBIDDEN_SYMBOL_RULES.length,
    definedSymbols: 0,
    violations: [],
    passed: false,
  };

  let st: fs.Stats;
  try {
    st = fs.statSync(absPath);
  } catch {
    return {
      arch,
      elfPath: relPath,
      available: false,
      error: `未找到 ${relPath}（尚未编译）`,
      mtimeMs: null,
      textBytes: null,
      rodataBytes: null,
      dataBytes: null,
      bssBytes: null,
      baselineTextBytes,
      deltaBytes: null,
      deltaPct: null,
      symbolGate: emptyGate,
    };
  }

  // Sanity-cap ELF reads at 64 MiB to protect server memory from corrupt outputs.
  if (!st.isFile() || st.size > 64 * 1024 * 1024) {
    return {
      arch,
      elfPath: relPath,
      available: false,
      error: !st.isFile() ? `${relPath} 不是常规文件` : `${relPath} 体积异常（> 64 MiB）`,
      mtimeMs: null,
      textBytes: null,
      rodataBytes: null,
      dataBytes: null,
      bssBytes: null,
      baselineTextBytes,
      deltaBytes: null,
      deltaPct: null,
      symbolGate: emptyGate,
    };
  }

  try {
    const buf = fs.readFileSync(absPath);
    const parsed = parseKernelElfBuffer(buf);
    const deltaBytes = parsed.textBytes - baselineTextBytes;
    const deltaPct = round1((deltaBytes / baselineTextBytes) * 100);
    return {
      arch,
      elfPath: relPath,
      available: true,
      mtimeMs: Math.round(st.mtimeMs),
      textBytes: parsed.textBytes,
      rodataBytes: parsed.rodataBytes,
      dataBytes: parsed.dataBytes,
      bssBytes: parsed.bssBytes,
      baselineTextBytes,
      deltaBytes,
      deltaPct,
      symbolGate: parsed.symbolGate,
    };
  } catch (err) {
    return {
      arch,
      elfPath: relPath,
      available: false,
      error: err instanceof Error ? err.message : String(err),
      mtimeMs: Math.round(st.mtimeMs),
      textBytes: null,
      rodataBytes: null,
      dataBytes: null,
      bssBytes: null,
      baselineTextBytes,
      deltaBytes: null,
      deltaPct: null,
      symbolGate: emptyGate,
    };
  }
}

// ---- Source LOC Scanner ----

export function readKernelSourceMetrics(repoRoot: string): KernelSourceMetrics {
  const kernelRoot = path.join(repoRoot, 'src', 'kernel');
  const subsystemMap = new Map<string, { files: number; lines: number }>();

  let files = 0;
  let lines = 0;
  let headerFiles = 0;
  let headerLines = 0;

  const walk = (dir: string, relPrefix: string) => {
    let entries: fs.Dirent[];
    try {
      entries = fs.readdirSync(dir, { withFileTypes: true });
    } catch {
      return;
    }
    entries.sort((a, b) => a.name.localeCompare(b.name));
    for (const ent of entries) {
      if (ent.name.startsWith('.')) continue;
      const abs = path.join(dir, ent.name);
      const rel = relPrefix ? `${relPrefix}/${ent.name}` : ent.name;
      if (ent.isDirectory()) {
        walk(abs, rel);
      } else if (ent.isFile()) {
        // Separate impl units (.c/.S) from headers (.h) and bucket arch/<target> separately.
        const isImpl = ent.name.endsWith('.c') || ent.name.endsWith('.S');
        const isHeader = ent.name.endsWith('.h');
        if (!isImpl && !isHeader) continue;
        let text: string;
        try {
          text = fs.readFileSync(abs, 'utf8');
        } catch {
          continue;
        }
        const count = countTextLines(text);
        if (isImpl) {
          files++;
          lines += count;
          const parts = rel.split('/');
          const bucket =
            parts[0] === 'arch' && parts.length >= 3
              ? `arch/${parts[1]}`
              : parts.length >= 2
                ? parts[0]
                : 'root';
          const prev = subsystemMap.get(bucket) ?? { files: 0, lines: 0 };
          prev.files++;
          prev.lines += count;
          subsystemMap.set(bucket, prev);
        } else {
          headerFiles++;
          headerLines += count;
        }
      }
    }
  };

  walk(kernelRoot, '');

  const subsystems: KernelSourceSubsystemStat[] = Array.from(subsystemMap.entries())
    .map(([name, stat]) => ({ name, files: stat.files, lines: stat.lines }))
    .sort((a, b) => b.lines - a.lines || a.name.localeCompare(b.name));

  const baselineLines = MONOLITHIC_BASELINE.sourceLines;
  const deltaLines = lines - baselineLines;
  const deltaPct = round1((deltaLines / baselineLines) * 100);

  return {
    files,
    lines,
    headerFiles,
    headerLines,
    baselineCommit: MONOLITHIC_BASELINE.commit,
    baselineFiles: MONOLITHIC_BASELINE.sourceFiles,
    baselineLines,
    deltaLines,
    deltaPct,
    subsystems,
  };
}

export function readKernelMetrics(repoRoot: string): KernelMetrics {
  return {
    measuredAt: Date.now(),
    baselineCommit: MONOLITHIC_BASELINE.commit,
    source: readKernelSourceMetrics(repoRoot),
    elf: {
      riscv: readKernelArchElfMetrics(repoRoot, 'riscv'),
      loongarch: readKernelArchElfMetrics(repoRoot, 'loongarch'),
    },
  };
}
