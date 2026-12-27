#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Automated sequential dual-architecture 3-group benchmark runner for xv6.

Executes strictly sequential (JOBS=1) benchmarks against isolated /tmp disk
image copies on the exact same host and QEMU binaries across:
  - Group A (macro-raw):    exp/group-a-baseline-v2 (monolithic baseline + rdtime)
  - Group B (macro-parity): exp/group-b-monolithic-v2 (21-item parity monolithic)
  - Group C (micro-9svc):   current working tree (9-service pure microkernel)

Collects:
  1. Live static footprint & TCB purity metrics (src/kernel C/ASM LOC, header
     LOC, subsystem breakdown, readelf -SW .text/.rodata/.data/.bss, embedded
     boot payload vs pure kernel .rodata, defined symbol count, and 9-category
     forbidden business-symbol gate).
  2. Macro wall-clock suites (cold boot to shell, vfsbench xv6fs/ext2/FAT32,
     usertests -q, plus Group C ipctest, svcrecovertest, fscktest, ipcdemo).
  3. In-guest zero-trap rdtime() nanosecond microbench suites (ipc, tax, proc,
     fs, smp across CPUS=1..4, and clean-boot single-target decomposed MTTR
     recording both pid_ns and e2e_ns).
"""

import argparse
import json
import math
import os
import platform
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]

ELF_FORBIDDEN_SYMBOL_RULES: list[tuple[str, re.Pattern[str]]] = [
    ("ext2 filesystem", re.compile(r"^ext2_")),
    ("fat32 filesystem", re.compile(r"^fat32_")),
    ("VFS layer", re.compile(r"^vfs_")),
    (
        "xv6fs / inode / directory layer",
        re.compile(
            r"^(?:fsinit|iinit|ialloc|iget|iput|ilock|iunlock|iunlockput|"
            r"iupdate|itrunc|ireclaim|dirlookup|dirlink|namei|nameiparent|"
            r"readi|writei|stati|balloc|bfree|bzero)$"
        ),
    ),
    (
        "block cache / raw block layer",
        re.compile(
            r"^(?:binit|bread|bwrite|brelse|bpin|bunpin|block_(?:read|write)_bytes)$"
        ),
    ),
    (
        "WAL log layer",
        re.compile(
            r"^(?:initlog|begin_op|end_op|log_write|recover_from_log|commit|install_trans)$"
        ),
    ),
    ("virtio block/PCI driver", re.compile(r"^(?:virtio_disk_|virtio_pci_|hal_disk_)")),
    (
        "UART / console driver",
        re.compile(
            r"^(?:uartinit|uartintr|uartstart|uartputc|uartgetc|uart_rx_pending|"
            r"uart_tx_pending|consoleinit|consoleintr|consoleread|consolewrite)$"
        ),
    ),
    (
        "process manager / boot CPIO / upward IPC hooks",
        re.compile(
            r"^(?:kfork|kwait|kfindpid|reparent|kexec|kexec_boot|procdump|sys_procdump|"
            r"initramfsinit|initramfs_lookup|proc_hook_register|exec_bind|"
            r"ipc_kcall|ipc_kcall_grant|ipc_kgrant)$"
        ),
    ),
]

ELF_ALLOWED_SYMBOLS = {"early_putc", "consputc", "uartputc_sync"}

MTTR_TARGETS = [
    "consoled",
    "timerd",
    "uartd",
    "virtio_diskd",
    "xv6fsd",
    "vfsd",
    "ext2d",
    "fat32d",
    "avalanche",
]

MB_START_RE = re.compile(
    r"\[MB\] START (?P<name>[A-Za-z0-9_]+) iters=(?P<iters>-?\d+) bytes=(?P<bytes>-?\d+)"
)
MB_END_RE = re.compile(
    r"\[MB\] END (?P<name>[A-Za-z0-9_]+) ok=(?P<ok>[01]) "
    r"ticks=(?P<ticks>-?\d+) ns=(?P<ns>\d+)(?: pid_ns=(?P<pid_ns>\d+))?"
)
MB_SUITE_RE = re.compile(r"\[MB\] SUITE (?P<mode>[A-Za-z0-9_]+) ok=(?P<ok>[01])")
VFSBENCH_W_RE = re.compile(r"vfsbench: write \d+ x \d+ bytes = (\d+) ticks")
VFSBENCH_R_RE = re.compile(r"vfsbench: read \d+ x \d+ bytes = (\d+) ticks")


class HostBusyError(RuntimeError):
    """Raised in --fail-fast-busy mode when host CPU/loadavg exceeds idle thresholds."""


def read_proc_stat_totals() -> tuple[int, int, int]:
    """Return (busy_jiffies, idle_jiffies, steal_jiffies) across all logical CPUs."""
    with open("/proc/stat", encoding="utf-8") as f:
        for line in f:
            if line.startswith("cpu "):
                vals = [int(x) for x in line.split()[1:]]
                # user(0), nice(1), system(2), idle(3), iowait(4), irq(5), softirq(6), steal(7)
                idle = vals[3] + (vals[4] if len(vals) > 4 else 0)
                steal = vals[7] if len(vals) > 7 else 0
                busy = sum(vals[:8]) - idle
                return busy, idle, steal
    raise RuntimeError("failed to parse 'cpu ' aggregate line in /proc/stat")


def read_loadavg() -> tuple[float, float, float, int, int]:
    """Return (load1, load5, load15, running_tasks, total_tasks) from /proc/loadavg."""
    raw = Path("/proc/loadavg").read_text(encoding="utf-8").strip().split()
    run_s, tot_s = raw[3].split("/", 1)
    return float(raw[0]), float(raw[1]), float(raw[2]), int(run_s), int(tot_s)


def read_pid_jiffies(pid: int) -> int:
    """Return total user+system jiffies consumed by thread-group `pid`."""
    try:
        data = Path(f"/proc/{pid}/stat").read_text(encoding="utf-8")
        after_comm = data.rsplit(")", 1)[1].split()
        # after_comm[0] is state (field 3); utime=field 14 (idx 11), stime=field 15 (idx 12),
        # cutime=field 16 (idx 13), cstime=field 17 (idx 14).
        return int(after_comm[11]) + int(after_comm[12]) + int(after_comm[13]) + int(after_comm[14])
    except OSError:
        return 0


def sample_host_cpu_window(duration_sec: float, sub_sec: float = 0.5) -> dict[str, float]:
    """Sample /proc/stat over duration_sec and return aggregate + peak sub-window busy%."""
    steps = max(1, int(round(duration_sec / sub_sec)))
    step_dt = duration_sec / steps
    b0, i0, s0 = read_proc_stat_totals()
    prev_b, prev_i = b0, i0
    max_sub_pct = 0.0
    for _ in range(steps):
        time.sleep(step_dt)
        bn, in_, _ = read_proc_stat_totals()
        db_s = max(0, bn - prev_b)
        di_s = max(0, in_ - prev_i)
        tot_s = db_s + di_s
        sub_pct = (100.0 * db_s / tot_s) if tot_s > 0 else 0.0
        if sub_pct > max_sub_pct:
            max_sub_pct = sub_pct
        prev_b, prev_i = bn, in_
    b1, i1, s1 = read_proc_stat_totals()
    db = max(0, b1 - b0)
    di = max(0, i1 - i0)
    ds = max(0, s1 - s0)
    tot = db + di
    busy_pct = (100.0 * db / tot) if tot > 0 else 0.0
    steal_pct = (100.0 * ds / tot) if tot > 0 else 0.0
    l1, l5, l15, running, total_tasks = read_loadavg()
    return {
        "busy_pct": round(busy_pct, 2),
        "max_sub_pct": round(max_sub_pct, 2),
        "steal_pct": round(steal_pct, 2),
        "load1": l1,
        "load5": l5,
        "load15": l15,
        "running_tasks": running,
        "total_tasks": total_tasks,
    }


class HostIdleGate:
    """Pre-trial, during-trial (non-QEMU subtraction), and post-trial host CPU gate."""

    def __init__(
        self,
        enabled: bool = False,
        pre_sample_sec: float = 3.5,
        post_sample_sec: float = 1.0,
        max_idle_cpu_pct: float = 10.0,
        max_sub_cpu_pct: float = 12.0,
        max_bg_cpu_pct: float = 10.0,
        max_loadavg: float = 1.8,
        strict_loadavg: bool = False,
        max_running_tasks: int = 2,
        max_trial_retries: int = 8,
        idle_timeout_sec: float = 600.0,
        fail_fast_busy: bool = False,
    ):
        self.enabled = enabled
        self.pre_sample_sec = pre_sample_sec
        self.post_sample_sec = post_sample_sec
        self.max_idle_cpu_pct = max_idle_cpu_pct
        self.max_sub_cpu_pct = max_sub_cpu_pct
        self.max_bg_cpu_pct = max_bg_cpu_pct
        self.max_loadavg = max_loadavg
        self.strict_loadavg = strict_loadavg
        self.max_running_tasks = max_running_tasks
        self.max_trial_retries = max_trial_retries
        self.idle_timeout_sec = idle_timeout_sec
        self.fail_fast_busy = fail_fast_busy

        self.accepted_trials = 0
        self.discarded_trials = 0
        self.wait_polls = 0
        self.max_observed_pre_pct = 0.0
        self.max_observed_bg_pct = 0.0
        self.max_observed_post_pct = 0.0
        self._own_load1 = 0.0
        self._last_ts = time.monotonic()

    def _decay_own_load(self, now: float | None = None) -> float:
        ts = time.monotonic() if now is None else now
        dt = max(0.0, ts - self._last_ts)
        self._own_load1 *= math.exp(-dt / 60.0)
        self._last_ts = ts
        return self._own_load1

    def record_own_qemu_run(self, duration_sec: float, avg_qemu_cores: float) -> None:
        now = time.monotonic()
        # First decay up to the start of the QEMU run if needed, then integrate run window.
        idle_dt = max(0.0, (now - self._last_ts) - max(0.0, duration_sec))
        if idle_dt > 0:
            self._own_load1 *= math.exp(-idle_dt / 60.0)
        if duration_sec > 0:
            decay = math.exp(-duration_sec / 60.0)
            self._own_load1 = self._own_load1 * decay + max(0.0, avg_qemu_cores) * (1.0 - decay)
        self._last_ts = now

    def summary(self) -> dict[str, Any]:
        return {
            "enabled": self.enabled,
            "pre_sample_sec": self.pre_sample_sec,
            "post_sample_sec": self.post_sample_sec,
            "max_idle_cpu_pct": self.max_idle_cpu_pct,
            "max_bg_cpu_pct": self.max_bg_cpu_pct,
            "max_loadavg": self.max_loadavg,
            "accepted_trials": self.accepted_trials,
            "discarded_trials": self.discarded_trials,
            "wait_polls": self.wait_polls,
            "max_accepted_pre_cpu_pct": round(self.max_observed_pre_pct, 2),
            "max_accepted_bg_cpu_pct": round(self.max_observed_bg_pct, 2),
            "max_accepted_post_cpu_pct": round(self.max_observed_post_pct, 2),
        }

    def _is_pre_quiet(self, snap: dict[str, float]) -> tuple[bool, str]:
        own_l1 = self._decay_own_load()
        ext_load1 = max(0.0, snap["load1"] - own_l1)
        reasons: list[str] = []
        if snap["busy_pct"] > self.max_idle_cpu_pct:
            reasons.append(f"busy={snap['busy_pct']:.2f}%>{self.max_idle_cpu_pct:.1f}%")
        if snap["max_sub_pct"] > self.max_sub_cpu_pct:
            reasons.append(f"peak_sub={snap['max_sub_pct']:.2f}%>{self.max_sub_cpu_pct:.1f}%")
        ultra_quiet_now = (
            not self.strict_loadavg
            and snap["busy_pct"] <= 6.0
            and snap["max_sub_pct"] <= 12.0
            and int(snap["running_tasks"]) <= 2
        )
        if ext_load1 > self.max_loadavg and not ultra_quiet_now:
            reasons.append(
                f"ext_load1={ext_load1:.2f}>{self.max_loadavg:.2f} "
                f"(raw={snap['load1']:.2f}, own={own_l1:.2f})"
            )
        if int(snap["running_tasks"]) > self.max_running_tasks:
            reasons.append(f"runnable={int(snap['running_tasks'])}>{self.max_running_tasks}")
        return (len(reasons) == 0), ", ".join(reasons)

    def wait_for_pre_idle(self, label: str) -> dict[str, float]:
        if not self.enabled:
            return {}
        deadline = time.monotonic() + self.idle_timeout_sec
        attempt = 0
        while True:
            snap = sample_host_cpu_window(self.pre_sample_sec, sub_sec=1.0)
            quiet, why = self._is_pre_quiet(snap)
            if quiet:
                return snap
            self.wait_polls += 1
            attempt += 1
            msg = (
                f"[idle-gate] host busy before {label}: {why} "
                f"(busy={snap['busy_pct']:.2f}%, load={snap['load1']:.2f}, "
                f"run={int(snap['running_tasks'])}/{int(snap['total_tasks'])})"
            )
            log(msg)
            if self.fail_fast_busy and attempt >= 2:
                raise HostBusyError(msg)
            if time.monotonic() >= deadline:
                raise TimeoutError(f"Timed out waiting for idle host before {label}: {why}")

    def verify_post_trial(
        self,
        label: str,
        pre_snap: dict[str, float],
        bg_cpu_pct: float,
        steal_pct: float,
    ) -> tuple[bool, str]:
        if not self.enabled:
            return True, ""
        post_snap = sample_host_cpu_window(self.post_sample_sec, sub_sec=1.0)
        reasons: list[str] = []
        if bg_cpu_pct > self.max_bg_cpu_pct:
            reasons.append(f"during_bg_cpu={bg_cpu_pct:.2f}%>{self.max_bg_cpu_pct:.1f}%")
        if steal_pct > 2.0:
            reasons.append(f"steal={steal_pct:.2f}%>2.0%")
        post_limit = self.max_idle_cpu_pct + 3.0
        if post_snap["busy_pct"] > post_limit:
            reasons.append(f"post_busy={post_snap['busy_pct']:.2f}%>{post_limit:.1f}%")
        if int(post_snap["running_tasks"]) > self.max_running_tasks + 1:
            reasons.append(f"post_runnable={int(post_snap['running_tasks'])}")
        if reasons:
            self.discarded_trials += 1
            why = ", ".join(reasons)
            log(
                f"[idle-gate] DISCARDING tainted trial {label}: {why} "
                f"(pre={pre_snap.get('busy_pct', 0.0):.2f}%, bg={bg_cpu_pct:.2f}%, "
                f"post={post_snap['busy_pct']:.2f}%, load1={post_snap['load1']:.2f})"
            )
            return False, why

        self.accepted_trials += 1
        self.max_observed_pre_pct = max(self.max_observed_pre_pct, pre_snap.get("busy_pct", 0.0))
        self.max_observed_bg_pct = max(self.max_observed_bg_pct, bg_cpu_pct)
        self.max_observed_post_pct = max(self.max_observed_post_pct, post_snap["busy_pct"])
        log(
            f"[idle-gate] CLEAN trial {label}: pre={pre_snap.get('busy_pct', 0.0):.2f}%, "
            f"bg_non_qemu={bg_cpu_pct:.2f}%, post={post_snap['busy_pct']:.2f}%, "
            f"load1={post_snap['load1']:.2f}"
        )
        return True, ""

    def run_gated_trial(self, label: str, fn: Any) -> Any:
        """Execute `fn() -> (result, bg_cpu_pct, steal_pct)` with automatic spike retry."""
        if not self.enabled:
            res, _, _ = fn()
            return res
        for retry in range(self.max_trial_retries):
            tlabel = label if retry == 0 else f"{label}[retry#{retry}]"
            pre_snap = self.wait_for_pre_idle(tlabel)
            res, bg_cpu_pct, steal_pct = fn()
            ok, _ = self.verify_post_trial(tlabel, pre_snap, bg_cpu_pct, steal_pct)
            if ok:
                return res
        raise HostBusyError(
            f"Exceeded {self.max_trial_retries} spike-discard retries on {label}"
        )


def log(msg: str) -> None:
    ts = time.strftime("%H:%M:%S")
    print(f"[{ts}] {msg}", flush=True)


def count_text_lines(content: str) -> int:
    """Match web/server/kernel-metrics.ts & Python str.splitlines() LOC count."""
    if not content:
        return 0
    lines = 0
    i = 0
    n = len(content)
    while i < n:
        lf = content.find("\n", i)
        lines += 1
        if lf == -1:
            break
        i = lf + 1
    return lines


def percentile_linear(sorted_vals: list[float], p: float) -> float:
    if not sorted_vals:
        return 0.0
    if len(sorted_vals) == 1:
        return float(sorted_vals[0])
    pos = (len(sorted_vals) - 1) * p
    lo = int(pos)
    hi = min(lo + 1, len(sorted_vals) - 1)
    frac = pos - lo
    return float(sorted_vals[lo] * (1.0 - frac) + sorted_vals[hi] * frac)


def summarize_trials(vals: list[float], ndigits: int = 4) -> dict[str, Any]:
    if not vals:
        return {"n": 0, "trials": [], "median": None, "iqr": None, "min": None, "max": None}
    sv = sorted(float(v) for v in vals)
    n = len(sv)
    if n % 2 == 1:
        med = sv[n // 2]
    else:
        med = 0.5 * (sv[n // 2 - 1] + sv[n // 2])
    q1 = percentile_linear(sv, 0.25)
    q3 = percentile_linear(sv, 0.75)
    iqr = q3 - q1
    span = sv[-1] - sv[0]
    return {
        "n": n,
        "trials": [round(float(v), ndigits) for v in vals],
        "median": round(med, ndigits),
        "iqr": round(iqr, ndigits),
        "span": round(span, ndigits),
        "min": round(sv[0], ndigits),
        "max": round(sv[-1], ndigits),
    }


def detect_host_info() -> dict[str, Any]:
    cpu_model = platform.processor() or "unknown"
    try:
        lscpu = subprocess.check_output(["lscpu"], text=True, stderr=subprocess.DEVNULL)
        for line in lscpu.splitlines():
            if line.startswith("Model name:"):
                cpu_model = line.split(":", 1)[1].strip()
                break
    except Exception:
        pass

    qemu_versions: dict[str, str] = {}
    for arch, binary in (("riscv", "qemu-system-riscv64"), ("loongarch", "qemu-system-loongarch64")):
        try:
            out = subprocess.check_output([binary, "--version"], text=True).splitlines()[0].strip()
            qemu_versions[arch] = out
        except Exception as exc:
            qemu_versions[arch] = f"unavailable ({exc})"

    return {
        "cpu_model": cpu_model,
        "cpu_threads": os.cpu_count() or 1,
        "kernel": platform.platform(),
        "qemu": qemu_versions,
        "measured_at_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    }


def scan_source_loc(tree_dir: Path, rel_subdir: str) -> dict[str, Any]:
    target = tree_dir / rel_subdir
    files = 0
    lines = 0
    header_files = 0
    header_lines = 0
    subsystems: dict[str, dict[str, int]] = {}

    if not target.is_dir():
        return {
            "files": 0,
            "lines": 0,
            "header_files": 0,
            "header_lines": 0,
            "subsystems": {},
        }

    for root, dirs, filenames in os.walk(target):
        dirs[:] = sorted(d for d in dirs if not d.startswith("."))
        for fname in sorted(filenames):
            if fname.startswith("."):
                continue
            is_impl = fname.endswith((".c", ".S"))
            is_hdr = fname.endswith(".h")
            if not is_impl and not is_hdr:
                continue
            fpath = Path(root) / fname
            rel = fpath.relative_to(target).as_posix()
            text = fpath.read_text(encoding="utf-8", errors="replace")
            cnt = count_text_lines(text)
            if is_impl:
                files += 1
                lines += cnt
                parts = rel.split("/")
                if parts[0] == "arch" and len(parts) >= 3:
                    bucket = f"arch/{parts[1]}"
                elif len(parts) >= 2:
                    bucket = parts[0]
                else:
                    bucket = "root"
                st = subsystems.setdefault(bucket, {"files": 0, "lines": 0})
                st["files"] += 1
                st["lines"] += cnt
            else:
                header_files += 1
                header_lines += cnt

    return {
        "files": files,
        "lines": lines,
        "header_files": header_files,
        "header_lines": header_lines,
        "subsystems": dict(sorted(subsystems.items(), key=lambda kv: (-kv[1]["lines"], kv[0]))),
    }


def inspect_kernel_elf(tree_dir: Path, arch: str) -> dict[str, Any]:
    elf_path = tree_dir / "build" / arch / "kernel" / "kernel"
    if not elf_path.is_file():
        raise FileNotFoundError(f"missing kernel ELF: {elf_path}")

    sec_out = subprocess.check_output(["readelf", "-SW", str(elf_path)], text=True)
    sec_sizes: dict[str, int] = {}
    # Match: [Nr] Name Type Address Off Size ...
    sec_re = re.compile(
        r"^\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+([0-9a-fA-F]+)\b"
    )
    for line in sec_out.splitlines():
        m = sec_re.match(line)
        if m:
            sec_sizes[m.group(1)] = int(m.group(2), 16)

    sym_out = subprocess.check_output(["readelf", "-Ws", str(elf_path)], text=True)
    defined_syms: dict[str, int] = {}
    for line in sym_out.splitlines():
        parts = line.split()
        if len(parts) < 8 or not parts[0].endswith(":"):
            continue
        try:
            val = int(parts[1], 16)
        except ValueError:
            continue
        sym_type, ndx, name = parts[3], parts[6], parts[7]
        if ndx == "UND" or sym_type in ("FILE", "SECTION") or name.startswith("$"):
            continue
        defined_syms[name] = val

    violations: list[dict[str, str]] = []
    violations_by_cat: dict[str, int] = {}
    for sym in sorted(defined_syms):
        if sym in ELF_ALLOWED_SYMBOLS:
            continue
        for cat, rx in ELF_FORBIDDEN_SYMBOL_RULES:
            if rx.search(sym):
                violations.append({"category": cat, "symbol": sym})
                violations_by_cat[cat] = violations_by_cat.get(cat, 0) + 1
                break

    rodata_bytes = sec_sizes.get(".rodata", 0)
    init_payload_bytes = 0
    if "_init_elf_start" in defined_syms and "_init_elf_end" in defined_syms:
        init_payload_bytes = max(0, defined_syms["_init_elf_end"] - defined_syms["_init_elf_start"])

    cpio_path = tree_dir / "build" / arch / "services.cpio"
    services_cpio_bytes = cpio_path.stat().st_size if cpio_path.is_file() else 0
    pure_rodata_bytes = max(0, rodata_bytes - init_payload_bytes)

    return {
        "elf_file_bytes": elf_path.stat().st_size,
        "text_bytes": sec_sizes.get(".text", 0),
        "rodata_bytes": rodata_bytes,
        "pure_kernel_rodata_bytes": pure_rodata_bytes,
        "embedded_init_elf_bytes": init_payload_bytes,
        "embedded_services_cpio_bytes": services_cpio_bytes,
        "data_bytes": sec_sizes.get(".data", 0),
        "bss_bytes": sec_sizes.get(".bss", 0),
        "defined_symbols": len(defined_syms),
        "forbidden_rules_total": len(ELF_FORBIDDEN_SYMBOL_RULES),
        "forbidden_categories_violated": len(violations_by_cat),
        "forbidden_symbol_violations": len(violations),
        "violations_by_category": violations_by_cat,
    }


def export_git_ref(ref: str, dst_dir: Path) -> str:
    sha = subprocess.check_output(["git", "rev-parse", ref], cwd=ROOT, text=True).strip()
    if dst_dir.exists():
        shutil.rmtree(dst_dir)
    dst_dir.mkdir(parents=True, exist_ok=True)
    archive = subprocess.Popen(
        ["git", "archive", sha],
        cwd=ROOT,
        stdout=subprocess.PIPE,
    )
    assert archive.stdout is not None
    subprocess.run(["tar", "-x", "-C", str(dst_dir)], stdin=archive.stdout, check=True)
    archive.stdout.close()
    if archive.wait() != 0:
        raise RuntimeError(f"git archive {ref} failed")
    return sha


def inject_monolithic_microbench(tree_dir: Path, is_group_a: bool) -> None:
    """Copy unified microbench.c into monolithic tree with -DMB_MONOLITHIC."""
    src_mb = ROOT / "src" / "user" / "tests" / "microbench.c"
    dst_mb = tree_dir / "src" / "user" / "microbench.c"
    shutil.copyfile(src_mb, dst_mb)

    makefile = tree_dir / "src" / "Makefile"
    mk_text = makefile.read_text(encoding="utf-8")
    if "_microbench" not in mk_text:
        target_anchor = "\t$(BUILD)/$U/_vfsbench\\\n"
        if target_anchor not in mk_text:
            raise RuntimeError(f"could not locate _vfsbench in {makefile}")
        mk_text = mk_text.replace(
            target_anchor,
            target_anchor + "\t$(BUILD)/$U/_microbench\\\n",
            1,
        )
        # Compile only microbench.o with -DMB_MONOLITHIC and strip _microbench
        # so kernel compiler flags and ELF remain 100% untouched.
        extra_rules = (
            "\n$(BUILD)/$U/microbench.o: CFLAGS += -DMB_MONOLITHIC\n"
            "$(BUILD)/$U/_microbench: $(BUILD)/$U/microbench.o $(ULIB) $(USER_LD)\n"
            "\t@mkdir -p $(dir $@)\n"
            "\t$(LD) $(LDFLAGS) -T $(USER_LD) -o $@ $< $(ULIB)\n"
            "\t$(OBJDUMP) -S $@ > $(BUILD)/$U/microbench.asm\n"
            "\t$(OBJDUMP) -t $@ | sed '1,/SYMBOL TABLE/d; s/ .* / /; /^$$/d' > $(BUILD)/$U/microbench.sym\n"
            "\t$(OBJCOPY) --strip-all $@\n"
        )
        mk_text += extra_rules
        makefile.write_text(mk_text, encoding="utf-8")

    if is_group_a:
        # Match 4000-block root xv6fs geometry of Group B/C so adding _microbench
        # still leaves ample free blocks for 3x128 KiB vfsbench and usertests.
        param_h = tree_dir / "src" / "kernel" / "param.h"
        p_text = param_h.read_text(encoding="utf-8")
        p_text_new = re.sub(
            r"^#define\s+FSSIZE\s+2000\b",
            "#define FSSIZE       4000",
            p_text,
            count=1,
            flags=re.MULTILINE,
        )
        param_h.write_text(p_text_new, encoding="utf-8")


def build_group_tree(tree_dir: Path, arches: list[str], targets: list[str], build_jobs: int = 8) -> None:
    for arch in arches:
        cmd = ["make", "-C", str(tree_dir / "src"), f"-j{build_jobs}", f"ARCH={arch}", *targets]
        log(f"Building {tree_dir.name} [{arch}]: {' '.join(targets)}")
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)


def copy_temp_fs_img(src_img: Path, label: str) -> Path:
    fd, tmp_name = tempfile.mkstemp(prefix=f"xv6-bench-{label}-", suffix=".img", dir="/tmp")
    os.close(fd)
    dst_img = Path(tmp_name)
    try:
        subprocess.run(
            ["cp", "--reflink=auto", str(src_img), str(dst_img)],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    except Exception:
        shutil.copyfile(src_img, dst_img)
    return dst_img


def make_qemu_cmd(tree_dir: Path, arch: str, cpus: int, fs_img: Path) -> list[str]:
    kernel = tree_dir / "build" / arch / "kernel" / "kernel"
    if arch == "loongarch":
        return [
            "qemu-system-loongarch64",
            "-machine",
            "virt",
            "-kernel",
            str(kernel),
            "-m",
            "1G",
            "-smp",
            str(cpus),
            "-nographic",
            "-no-reboot",
            "-net",
            "none",
            "-drive",
            f"file={fs_img},if=none,format=raw,id=x0",
            "-device",
            "virtio-blk-pci,drive=x0,disable-legacy=on,vectors=0",
        ]
    return [
        "qemu-system-riscv64",
        "-machine",
        "virt",
        "-bios",
        "none",
        "-kernel",
        str(kernel),
        "-m",
        "128M",
        "-smp",
        str(cpus),
        "-nographic",
        "-global",
        "virtio-mmio.force-legacy=false",
        "-drive",
        f"file={fs_img},if=none,format=raw,id=x0",
        "-device",
        "virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0",
    ]


class QemuSession:
    """Strictly single-instance QEMU harness with sub-ms select() prompt detection."""

    def __init__(self, tree_dir: Path, arch: str, cpus: int, label: str):
        self.tree_dir = tree_dir
        self.arch = arch
        self.cpus = cpus
        self.label = label
        self.src_img = tree_dir / "build" / arch / "fs.img"
        self.tmp_img: Path | None = None
        self.proc: subprocess.Popen[bytes] | None = None
        self.raw_log = bytearray()
        self.boot_wall_ns = 0
        self._host_b0 = 0
        self._host_i0 = 0
        self._host_s0 = 0
        self._self_j0 = 0
        self._t_enter = 0.0
        self.session_wall_sec = 0.0
        self.avg_qemu_cores = 0.0
        self.bg_cpu_pct = 0.0
        self.steal_pct = 0.0

    def __enter__(self) -> "QemuSession":
        self.tmp_img = copy_temp_fs_img(self.src_img, f"{self.label}-{self.arch}")
        cmd = make_qemu_cmd(self.tree_dir, self.arch, self.cpus, self.tmp_img)
        self._host_b0, self._host_i0, self._host_s0 = read_proc_stat_totals()
        self._self_j0 = read_pid_jiffies(os.getpid())
        self._t_enter = time.monotonic()
        t0 = time.monotonic_ns()
        self.proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            preexec_fn=os.setsid,
        )
        assert self.proc.stdout is not None
        os.set_blocking(self.proc.stdout.fileno(), False)
        self._wait_for_prompt(start_offset=0, timeout_sec=30.0, require_init_banner=True)
        self.boot_wall_ns = time.monotonic_ns() - t0
        return self

    def snapshot_bg_cpu(self) -> tuple[float, float]:
        """Compute non-QEMU background host CPU% and steal% accumulated during session."""
        qemu_j = read_pid_jiffies(self.proc.pid) if self.proc is not None else 0
        hb1, hi1, hs1 = read_proc_stat_totals()
        sj1 = read_pid_jiffies(os.getpid())
        self.session_wall_sec = max(0.001, time.monotonic() - self._t_enter)
        clk_tck = float(os.sysconf("SC_CLK_TCK"))
        self.avg_qemu_cores = qemu_j / (clk_tck * self.session_wall_sec)
        d_hb = max(0, hb1 - self._host_b0)
        d_hi = max(0, hi1 - self._host_i0)
        d_hs = max(0, hs1 - self._host_s0)
        d_tot = d_hb + d_hi
        d_self = max(0, sj1 - self._self_j0)
        d_other = max(0, d_hb - qemu_j - d_self)
        self.bg_cpu_pct = (100.0 * d_other / d_tot) if d_tot > 0 else 0.0
        self.steal_pct = (100.0 * d_hs / d_tot) if d_tot > 0 else 0.0
        return self.bg_cpu_pct, self.steal_pct

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        if self.proc is not None:
            self.snapshot_bg_cpu()
            try:
                if self.proc.poll() is None and self.proc.stdin:
                    self.proc.stdin.write(b"\x01x")
                    self.proc.stdin.flush()
                    self.proc.wait(timeout=1.0)
            except Exception:
                pass
            for sig in (signal.SIGTERM, signal.SIGKILL):
                try:
                    os.killpg(self.proc.pid, sig)
                except ProcessLookupError:
                    break
                except Exception:
                    pass
                try:
                    self.proc.wait(timeout=0.5)
                    break
                except Exception:
                    pass
        if self.tmp_img is not None:
            try:
                self.tmp_img.unlink()
            except OSError:
                pass

    def _check_no_panic(self, text_slice: str) -> None:
        if "panic:" in text_slice:
            raise RuntimeError(f"Guest kernel panic in {self.label} [{self.arch}]:\n{text_slice[-1500:]}")

    def _wait_for_prompt(
        self,
        start_offset: int,
        timeout_sec: float,
        require_init_banner: bool = False,
        expect_substr: str | None = None,
    ) -> str:
        assert self.proc is not None and self.proc.stdout is not None
        fd = self.proc.stdout.fileno()
        deadline = time.monotonic() + timeout_sec

        while time.monotonic() < deadline:
            rlist, _, _ = select.select([fd], [], [], 0.005)
            if rlist:
                while True:
                    try:
                        chunk = os.read(fd, 8192)
                        if not chunk:
                            break
                        self.raw_log.extend(chunk)
                    except BlockingIOError:
                        break

            tail = self.raw_log[start_offset:].decode("utf-8", "replace")
            self._check_no_panic(tail)

            if require_init_banner and "init: starting sh" not in tail:
                if self.proc.poll() is not None:
                    raise RuntimeError(f"QEMU exited early during boot: {tail}")
                continue

            if expect_substr is not None and expect_substr not in tail:
                if self.proc.poll() is not None:
                    raise RuntimeError(
                        f"QEMU exited before '{expect_substr}' in {self.label}:\n{tail[-1500:]}"
                    )
                continue

            # Shell prints "$ " when ready for the next foreground command.
            stripped = tail.rstrip(" ")
            if len(self.raw_log) > start_offset and (
                tail.endswith("$ ") or stripped.endswith("\n$") or tail == "$"
            ):
                return tail

            if self.proc.poll() is not None:
                raise RuntimeError(f"QEMU exited unexpectedly in {self.label}:\n{tail[-1500:]}")

        tail = self.raw_log[start_offset:].decode("utf-8", "replace")
        raise TimeoutError(
            f"Timeout ({timeout_sec}s) waiting for prompt in {self.label} [{self.arch}]:\n{tail[-1500:]}"
        )

    def run_cmd(
        self,
        cmd: str,
        timeout_sec: float = 180.0,
        expect_substr: str | None = None,
    ) -> tuple[str, int]:
        assert self.proc is not None and self.proc.stdin is not None
        start_off = len(self.raw_log)
        payload = (cmd + "\n").encode("utf-8")
        t0 = time.monotonic_ns()
        self.proc.stdin.write(payload)
        self.proc.stdin.flush()
        out = self._wait_for_prompt(
            start_offset=start_off,
            timeout_sec=timeout_sec,
            expect_substr=expect_substr,
        )
        wall_ns = time.monotonic_ns() - t0
        return out, wall_ns


def parse_microbench_output(output: str, expected_mode: str) -> dict[str, dict[str, Any]]:
    starts: dict[str, tuple[int, int]] = {}
    records: dict[str, dict[str, Any]] = {}
    suite_ok = False

    for line in output.splitlines():
        line_s = line.strip()
        m_start = MB_START_RE.search(line_s)
        if m_start:
            starts[m_start.group("name")] = (
                int(m_start.group("iters")),
                int(m_start.group("bytes")),
            )
            continue
        m_end = MB_END_RE.search(line_s)
        if m_end:
            name = m_end.group("name")
            ok = int(m_end.group("ok"))
            if ok != 1:
                raise RuntimeError(f"microbench item {name} failed (ok=0):\n{output}")
            iters, nbytes = starts.get(name, (1, 0))
            rec: dict[str, Any] = {
                "iters": iters,
                "bytes": nbytes,
                "ticks": int(m_end.group("ticks")),
                "ns": int(m_end.group("ns")),
            }
            if m_end.group("pid_ns") is not None:
                rec["pid_ns"] = int(m_end.group("pid_ns"))
            records[name] = rec
            continue
        m_suite = MB_SUITE_RE.search(line_s)
        if m_suite and m_suite.group("mode") == expected_mode:
            if int(m_suite.group("ok")) != 1:
                raise RuntimeError(f"microbench suite {expected_mode} reported ok=0:\n{output}")
            suite_ok = True

    if not suite_ok:
        raise RuntimeError(f"missing '[MB] SUITE {expected_mode} ok=1' in output:\n{output}")
    return records


def run_macro_suite(
    tree_dir: Path,
    group_id: str,
    arch: str,
    trials: int,
    long_trials: int,
    idle_gate: HostIdleGate,
    run_boot_vfs: bool = True,
    run_usertests: bool = True,
    skip_completed: bool = False,
    existing: dict[str, Any] | None = None,
    on_progress: Any = None,
) -> dict[str, Any]:
    out: dict[str, Any] = dict(existing) if existing else {}

    if run_boot_vfs and not (skip_completed and "vfsbench_fat32_s" in out):
        partial_bv: list[list[Any]] = list(out.get("_partial_boot_vfs", []))
        for t in range(len(partial_bv), trials):
            label = f"{group_id}:{arch}:macro-t{t + 1}/{trials}"
            log(f"[{group_id}:{arch}] macro boot + vfsbench trial {t + 1}/{trials}")

            def _once(idx: int = t) -> tuple[tuple[float, float, str, float, str, float, str], float, float]:
                with QemuSession(
                    tree_dir, arch, cpus=3, label=f"{group_id}-macro-t{idx + 1}"
                ) as sess:
                    b_s = sess.boot_wall_ns / 1e9

                    out_x, ns_x = sess.run_cmd(
                        "vfsbench /bench.tmp 3 128",
                        timeout_sec=120.0,
                        expect_substr="vfsbench: read",
                    )
                    mw_x = VFSBENCH_W_RE.search(out_x)
                    mr_x = VFSBENCH_R_RE.search(out_x)
                    if not mw_x or not mr_x:
                        raise RuntimeError(f"failed to parse xv6fs vfsbench output:\n{out_x}")

                    sess.run_cmd("mkdir /mnt", timeout_sec=30.0)
                    sess.run_cmd("mount ext2 /mnt", timeout_sec=30.0, expect_substr="mount: ext2")
                    out_e, ns_e = sess.run_cmd(
                        "vfsbench /mnt/bench.tmp 3 256",
                        timeout_sec=180.0,
                        expect_substr="vfsbench: read",
                    )
                    mw_e = VFSBENCH_W_RE.search(out_e)
                    mr_e = VFSBENCH_R_RE.search(out_e)
                    if not mw_e or not mr_e:
                        raise RuntimeError(f"failed to parse ext2 vfsbench output:\n{out_e}")

                    sess.run_cmd("mkdir /fat", timeout_sec=30.0)
                    sess.run_cmd(
                        "mount fat32 /fat", timeout_sec=30.0, expect_substr="mount: fat32"
                    )
                    out_f, ns_f = sess.run_cmd(
                        "vfsbench /fat/bench.tmp 3 256",
                        timeout_sec=180.0,
                        expect_substr="vfsbench: read",
                    )
                    mw_f = VFSBENCH_W_RE.search(out_f)
                    mr_f = VFSBENCH_R_RE.search(out_f)
                    if not mw_f or not mr_f:
                        raise RuntimeError(f"failed to parse fat32 vfsbench output:\n{out_f}")

                    bg_pct, st_pct = sess.snapshot_bg_cpu()
                    idle_gate.record_own_qemu_run(sess.session_wall_sec, sess.avg_qemu_cores)
                return (
                    (
                        b_s,
                        ns_x / 1e9,
                        f"{mw_x.group(1)}t/{mr_x.group(1)}t",
                        ns_e / 1e9,
                        f"{mw_e.group(1)}t/{mr_e.group(1)}t",
                        ns_f / 1e9,
                        f"{mw_f.group(1)}t/{mr_f.group(1)}t",
                    ),
                    bg_pct,
                    st_pct,
                )

            b_s, x_s, x_t, e_s, e_t, f_s, f_t = idle_gate.run_gated_trial(label, _once)
            partial_bv.append([b_s, x_s, x_t, e_s, e_t, f_s, f_t])
            out["_partial_boot_vfs"] = partial_bv
            if on_progress is not None:
                on_progress(out)

        boot_sec = [float(r[0]) for r in partial_bv[:trials]]
        xv6_sec = [float(r[1]) for r in partial_bv[:trials]]
        xv6_ticks = [str(r[2]) for r in partial_bv[:trials]]
        ext2_sec = [float(r[3]) for r in partial_bv[:trials]]
        ext2_ticks = [str(r[4]) for r in partial_bv[:trials]]
        fat_sec = [float(r[5]) for r in partial_bv[:trials]]
        fat_ticks = [str(r[6]) for r in partial_bv[:trials]]
        out.pop("_partial_boot_vfs", None)
        out["cold_boot_s"] = summarize_trials(boot_sec, 4)
        out["cold_boot_ms"] = summarize_trials([v * 1000.0 for v in boot_sec], 2)
        out["vfsbench_xv6fs_s"] = {**summarize_trials(xv6_sec, 4), "ticks": xv6_ticks}
        out["vfsbench_ext2_s"] = {**summarize_trials(ext2_sec, 4), "ticks": ext2_ticks}
        out["vfsbench_fat32_s"] = {**summarize_trials(fat_sec, 4), "ticks": fat_ticks}
        if on_progress is not None:
            on_progress(out)

    if run_usertests and not (skip_completed and "usertests_q_s" in out):
        ut_sec: list[float] = []
        for t in range(long_trials):
            label = f"{group_id}:{arch}:usertests-t{t + 1}/{long_trials}"
            log(f"[{group_id}:{arch}] usertests -q trial {t + 1}/{long_trials}")

            def _ut_once(idx: int = t) -> tuple[float, float, float]:
                with QemuSession(
                    tree_dir, arch, cpus=3, label=f"{group_id}-ut-t{idx + 1}"
                ) as sess:
                    _, ns_u = sess.run_cmd(
                        "usertests -q",
                        timeout_sec=600.0,
                        expect_substr="ALL TESTS PASSED",
                    )
                    bg_pct, st_pct = sess.snapshot_bg_cpu()
                    idle_gate.record_own_qemu_run(sess.session_wall_sec, sess.avg_qemu_cores)
                return ns_u / 1e9, bg_pct, st_pct

            ut_sec.append(idle_gate.run_gated_trial(label, _ut_once))
        out["usertests_q_s"] = summarize_trials(ut_sec, 4)
        if on_progress is not None:
            on_progress(out)

    return out


def run_special_microkernel_suites(
    tree_dir: Path,
    arch: str,
    trials: int,
    long_trials: int,
    idle_gate: HostIdleGate,
    only_targets: set[str] | None = None,
    skip_completed: bool = False,
    existing: dict[str, Any] | None = None,
    on_progress: Any = None,
) -> dict[str, Any]:
    specs = [
        ("ipctest", "ipctest", "=== ALL IPC TESTS PASSED! ===", long_trials, 240.0),
        ("svcrecovertest", "svcrecovertest", "svcrecovertest: ALL_OK", long_trials, 360.0),
        ("fscktest", "fscktest", "fscktest: ALL_OK [TOKEN:FSCK_SELF_HEAL_OK_6204]", trials, 120.0),
        ("ipcdemo", "ipcdemo", "[ipcdemo] SUMMARY mode=all ok=1", trials, 120.0),
    ]
    results: dict[str, Any] = dict(existing) if existing else {}
    for key, cmd, expect, n_trials, timeout_sec in specs:
        if only_targets and key not in only_targets:
            continue
        if skip_completed and f"{key}_s" in results:
            log(f"[c:{arch}] skipping already-completed special.{key}")
            continue
        vals: list[float] = []
        for t in range(n_trials):
            label = f"c:{arch}:{key}-t{t + 1}/{n_trials}"
            log(f"[c:{arch}] {key} trial {t + 1}/{n_trials}")

            def _sp_once(
                idx: int = t,
                c_key: str = key,
                c_cmd: str = cmd,
                c_exp: str = expect,
                c_to: float = timeout_sec,
            ) -> tuple[float, float, float]:
                with QemuSession(
                    tree_dir, arch, cpus=3, label=f"c-{c_key}-t{idx + 1}"
                ) as sess:
                    _, wall_ns = sess.run_cmd(c_cmd, timeout_sec=c_to, expect_substr=c_exp)
                    bg_pct, st_pct = sess.snapshot_bg_cpu()
                    idle_gate.record_own_qemu_run(sess.session_wall_sec, sess.avg_qemu_cores)
                return wall_ns / 1e9, bg_pct, st_pct

            vals.append(idle_gate.run_gated_trial(label, _sp_once))
        results[f"{key}_s"] = summarize_trials(vals, 4)
        if on_progress is not None:
            on_progress(results)
    return results


def aggregate_microbench_trials(
    trial_dicts: list[dict[str, dict[str, Any]]],
) -> dict[str, Any]:
    if not trial_dicts:
        return {}
    keys = list(trial_dicts[0].keys())
    out: dict[str, Any] = {}
    for k in keys:
        ns_list = [float(td[k]["ns"]) for td in trial_dicts if k in td]
        ticks_list = [int(td[k]["ticks"]) for td in trial_dicts if k in td]
        iters = int(trial_dicts[0][k]["iters"])
        nbytes = int(trial_dicts[0][k]["bytes"])

        entry: dict[str, Any] = {
            "iters": iters,
            "bytes": nbytes,
            "ticks": ticks_list,
            "guest_ns": summarize_trials(ns_list, 1),
            "total_ms": summarize_trials([ns / 1e6 for ns in ns_list], 3),
        }
        if iters > 0:
            entry["us_per_iter"] = summarize_trials([ns / (1000.0 * iters) for ns in ns_list], 3)
            entry["ms_per_iter"] = summarize_trials([ns / (1e6 * iters) for ns in ns_list], 4)
            entry["ops_per_sec"] = summarize_trials(
                [(iters * 1e9) / ns if ns > 0 else 0.0 for ns in ns_list], 2
            )
            entry["kops_per_sec"] = summarize_trials(
                [(iters * 1e6) / ns if ns > 0 else 0.0 for ns in ns_list], 3
            )
        if nbytes > 0 and iters > 0:
            # For fs/tax/grant/pipe_4K: total transferred bytes across timed loop:
            # Note: fs_seq3 / fs_conc3 / smp_fs_conc3 pass iters=3, bytes=sum(sizes),
            # where each worker does write + read (2x total_bytes)!
            if k in ("fs_seq3", "fs_conc3", "smp_fs_seq3", "smp_fs_conc3"):
                xfer_bytes = 2.0 * float(nbytes)
            else:
                xfer_bytes = float(iters) * float(nbytes)
            mib = xfer_bytes / (1024.0 * 1024.0)
            entry["mib_per_sec"] = summarize_trials(
                [(mib * 1e9) / ns if ns > 0 else 0.0 for ns in ns_list], 3
            )
        if "pid_ns" in trial_dicts[0][k]:
            pid_ns_list = [float(td[k]["pid_ns"]) for td in trial_dicts if k in td]
            probe_ms_list = [
                max(0.0, (float(td[k]["ns"]) - float(td[k]["pid_ns"])) / 1e6)
                for td in trial_dicts
                if k in td
            ]
            entry["pid_ms"] = summarize_trials([p / 1e6 for p in pid_ns_list], 3)
            entry["probe_heal_ms"] = summarize_trials(probe_ms_list, 3)

        out[k] = entry
    return out


def run_microbench_mode(
    tree_dir: Path,
    group_id: str,
    arch: str,
    mode: str,
    trials: int,
    idle_gate: HostIdleGate,
    cpus: int = 3,
    timeout_sec: float = 300.0,
    existing: dict[str, Any] | None = None,
    on_progress: Any = None,
) -> dict[str, Any]:
    trial_dicts: list[dict[str, dict[str, Any]]] = list(
        (existing or {}).get("_partial_trials", [])
    )
    for t in range(len(trial_dicts), trials):
        label = f"{group_id}:{arch}:mb-{mode}-c{cpus}-t{t + 1}/{trials}"
        log(f"[{group_id}:{arch}] microbench {mode} (CPUS={cpus}) trial {t + 1}/{trials}")

        def _mb_once(idx: int = t) -> tuple[dict[str, dict[str, Any]], float, float]:
            with QemuSession(
                tree_dir, arch, cpus=cpus, label=f"{group_id}-mb-{mode}-c{cpus}-t{idx + 1}"
            ) as sess:
                out, _ = sess.run_cmd(
                    f"microbench {mode}",
                    timeout_sec=timeout_sec,
                    expect_substr=f"[MB] SUITE {mode} ok=1",
                )
                bg_pct, st_pct = sess.snapshot_bg_cpu()
                idle_gate.record_own_qemu_run(sess.session_wall_sec, sess.avg_qemu_cores)
            return parse_microbench_output(out, mode), bg_pct, st_pct

        trial_dicts.append(idle_gate.run_gated_trial(label, _mb_once))
        if on_progress is not None and len(trial_dicts) < trials:
            on_progress({"_partial_trials": trial_dicts})
    return aggregate_microbench_trials(trial_dicts[:trials])


def run_clean_boot_mttr(
    tree_dir: Path,
    arch: str,
    trials: int,
    idle_gate: HostIdleGate,
    only_targets: list[str] | None = None,
    skip_completed: bool = False,
    existing: dict[str, Any] | None = None,
    on_progress: Any = None,
) -> dict[str, Any]:
    """Run each MTTR service target from a brand-new, unpolluted QEMU boot."""
    all_targets: dict[str, Any] = dict(existing) if existing else {}
    targets = only_targets if only_targets else MTTR_TARGETS
    for svc in targets:
        rec_key = "mttr_avalanche6" if svc in ("avalanche", "avalanche6") else f"mttr_{svc}"
        if skip_completed and rec_key in all_targets:
            log(f"[c:{arch}] skipping already-completed mttr_one {svc}")
            continue
        trial_dicts: list[dict[str, dict[str, Any]]] = []
        for t in range(trials):
            label = f"c:{arch}:mttr_one-{svc}-t{t + 1}/{trials}"
            log(f"[c:{arch}] clean-boot mttr_one {svc} trial {t + 1}/{trials}")

            def _mttr_once(
                idx: int = t, c_svc: str = svc
            ) -> tuple[dict[str, dict[str, Any]], float, float]:
                with QemuSession(
                    tree_dir, arch, cpus=3, label=f"c-mttr-{c_svc}-t{idx + 1}"
                ) as sess:
                    out, _ = sess.run_cmd(
                        f"microbench mttr_one {c_svc}",
                        timeout_sec=120.0,
                        expect_substr="[MB] SUITE mttr_one ok=1",
                    )
                    bg_pct, st_pct = sess.snapshot_bg_cpu()
                    idle_gate.record_own_qemu_run(sess.session_wall_sec, sess.avg_qemu_cores)
                    idle_gate.record_own_qemu_run(sess.session_wall_sec, sess.avg_qemu_cores)
                return parse_microbench_output(out, "mttr_one"), bg_pct, st_pct

            trial_dicts.append(idle_gate.run_gated_trial(label, _mttr_once))
        agg = aggregate_microbench_trials(trial_dicts)
        all_targets.update(agg)
        if on_progress is not None:
            on_progress(all_targets)
    return all_targets


def parse_csv_arg(val: str) -> list[str]:
    return [x.strip() for x in val.split(",") if x.strip()]


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Sequential 3-group dual-architecture xv6 benchmark runner."
    )
    parser.add_argument("--groups", default="a,b,c", help="comma list of groups: a,b,c")
    parser.add_argument(
        "--arches", default="riscv,loongarch", help="comma list of arches: riscv,loongarch"
    )
    parser.add_argument(
        "--suites",
        default="all",
        help=(
            "comma list: all or prepare,static,macro,macro_boot_vfs,usertests,"
            "ipc,tax,proc,fs,smp,mttr,special"
        ),
    )
    parser.add_argument("--trials", type=int, default=3, help="trials per standard workload")
    parser.add_argument(
        "--long-trials",
        type=int,
        default=2,
        help="trials per long regression suite (usertests -q, ipctest, svcrecovertest)",
    )
    parser.add_argument(
        "--smp-cpus",
        default="1,2,3,4",
        help="comma list of SMP vCPU counts for smp suite (default: 1,2,3,4)",
    )
    parser.add_argument(
        "--mttr-targets",
        default="",
        help="optional comma subset of MTTR_TARGETS for mttr suite",
    )
    parser.add_argument(
        "--special-targets",
        default="",
        help="optional comma subset of special suites (ipctest,svcrecovertest,fscktest,ipcdemo)",
    )
    parser.add_argument(
        "--skip-build-c",
        action="store_true",
        help="reuse already built Group C kernel/fs.img when unchanged",
    )
    parser.add_argument(
        "--resume",
        action="store_true",
        help="merge newly measured suites into existing --out-json report",
    )
    parser.add_argument(
        "--skip-completed",
        action="store_true",
        help="when used with --resume, skip suites/CPUs/targets already present in --out-json",
    )
    parser.add_argument(
        "--wait-idle",
        action="store_true",
        help=(
            "gate every trial on quiet host CPU (/proc/stat + /proc/loadavg) and "
            "discard/retry any trial with background host CPU spikes"
        ),
    )
    parser.add_argument(
        "--idle-sample-sec",
        type=float,
        default=3.5,
        help="pre-trial /proc/stat sampling duration in seconds (default: 3.5)",
    )
    parser.add_argument(
        "--post-sample-sec",
        type=float,
        default=1.0,
        help="post-trial /proc/stat verification duration in seconds (default: 1.0)",
    )
    parser.add_argument(
        "--max-idle-cpu-pct",
        type=float,
        default=10.0,
        help="max host non-idle CPU%% allowed before starting a trial (default: 10.0)",
    )
    parser.add_argument(
        "--max-bg-cpu-pct",
        type=float,
        default=10.0,
        help="max non-QEMU background host CPU%% allowed during a trial (default: 10.0)",
    )
    parser.add_argument(
        "--max-loadavg",
        type=float,
        default=1.8,
        help="max 1-minute external /proc/loadavg allowed before starting a trial (default: 1.8)",
    )
    parser.add_argument(
        "--strict-loadavg",
        action="store_true",
        help="enforce --max-loadavg even when real-time /proc/stat is <5%% and runnable==1",
    )
    parser.add_argument(
        "--max-running-tasks",
        type=int,
        default=2,
        help="max runnable tasks in /proc/loadavg before starting a trial (default: 2)",
    )
    parser.add_argument(
        "--max-trial-retries",
        type=int,
        default=8,
        help="max spike-discard retries per trial (default: 8)",
    )
    parser.add_argument(
        "--idle-timeout-sec",
        type=float,
        default=600.0,
        help="max seconds to wait for pre-trial host idle in standalone mode (default: 600)",
    )
    parser.add_argument(
        "--fail-fast-busy",
        action="store_true",
        help="checkpoint and exit with code 75 immediately when host is busy (for schedule timers)",
    )
    parser.add_argument("--group-a-ref", default="exp/group-a-baseline-v2")
    parser.add_argument("--group-b-ref", default="exp/group-b-monolithic-v2")
    parser.add_argument(
        "--work-dir",
        default="/tmp/xv6-three-way-bench",
        help="isolated /tmp build directory for Group A & Group B v2 checkouts",
    )
    parser.add_argument(
        "--reuse-work-dir",
        action="store_true",
        help="reuse already prepared /tmp Group A & Group B v2 build trees",
    )
    parser.add_argument(
        "--out-json",
        default="/tmp/xv6-three-way-bench/results.json",
        help="path to write structured JSON benchmark report",
    )
    args = parser.parse_args()

    groups = parse_csv_arg(args.groups)
    arches = parse_csv_arg(args.arches)
    raw_suites = parse_csv_arg(args.suites)
    if "all" in raw_suites:
        suites = {"static", "macro", "ipc", "tax", "proc", "fs", "smp", "mttr", "special"}
    else:
        suites = set(raw_suites)

    smp_cpus = [int(x) for x in parse_csv_arg(args.smp_cpus)]
    mttr_subset = parse_csv_arg(args.mttr_targets) or None
    special_subset = set(parse_csv_arg(args.special_targets)) if args.special_targets else None

    idle_gate = HostIdleGate(
        enabled=args.wait_idle,
        pre_sample_sec=args.idle_sample_sec,
        post_sample_sec=args.post_sample_sec,
        max_idle_cpu_pct=args.max_idle_cpu_pct,
        max_sub_cpu_pct=max(args.max_idle_cpu_pct * 1.8, 18.0),
        max_bg_cpu_pct=args.max_bg_cpu_pct,
        max_loadavg=args.max_loadavg,
        strict_loadavg=args.strict_loadavg,
        max_running_tasks=args.max_running_tasks,
        max_trial_retries=args.max_trial_retries,
        idle_timeout_sec=args.idle_timeout_sec,
        fail_fast_busy=args.fail_fast_busy,
    )

    out_path = Path(args.out_json).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    prev_report: dict[str, Any] = {}
    if args.resume and out_path.is_file():
        prev_report = json.loads(out_path.read_text(encoding="utf-8"))

    work_dir = Path(args.work_dir).resolve()
    work_dir.mkdir(parents=True, exist_ok=True)

    group_dirs: dict[str, Path] = {}
    group_commits: dict[str, str] = {}
    static_metrics: dict[str, Any] = {}

    # Prepare & build requested groups
    if "a" in groups:
        dir_a = work_dir / "group_a"
        if not (args.reuse_work_dir and (dir_a / "src" / "Makefile").is_file()):
            sha_a = export_git_ref(args.group_a_ref, dir_a)
            src_loc_a = scan_source_loc(dir_a, "src/kernel")
            # Build unmodified kernel ELF first for 100% authentic Group A static ELF metrics.
            build_group_tree(dir_a, arches, ["kernel/kernel"])
            elf_a = {arch: inspect_kernel_elf(dir_a, arch) for arch in arches}
            static_metrics["a"] = {
                "ref": args.group_a_ref,
                "commit": sha_a,
                "kernel_source": src_loc_a,
                "user_srv_source": {"files": 0, "lines": 0, "header_files": 0, "header_lines": 0},
                "elf": elf_a,
            }
            if suites - {"static"}:
                inject_monolithic_microbench(dir_a, is_group_a=True)
                build_group_tree(dir_a, arches, ["kernel/kernel", "fs.img"])
        else:
            sha_a = subprocess.check_output(
                ["git", "rev-parse", args.group_a_ref], cwd=ROOT, text=True
            ).strip()
            if "a" in prev_report.get("static", {}):
                static_metrics["a"] = prev_report["static"]["a"]
            else:
                static_metrics["a"] = {
                    "ref": args.group_a_ref,
                    "commit": sha_a,
                    "kernel_source": scan_source_loc(dir_a, "src/kernel"),
                    "user_srv_source": {
                        "files": 0,
                        "lines": 0,
                        "header_files": 0,
                        "header_lines": 0,
                    },
                    "elf": {arch: inspect_kernel_elf(dir_a, arch) for arch in arches},
                }
        group_dirs["a"] = dir_a
        group_commits["a"] = sha_a

    if "b" in groups:
        dir_b = work_dir / "group_b"
        if not (args.reuse_work_dir and (dir_b / "src" / "Makefile").is_file()):
            sha_b = export_git_ref(args.group_b_ref, dir_b)
            src_loc_b = scan_source_loc(dir_b, "src/kernel")
            inject_monolithic_microbench(dir_b, is_group_a=False)
            targets_b = ["kernel/kernel"] if suites == {"static"} else ["kernel/kernel", "fs.img"]
            build_group_tree(dir_b, arches, targets_b)
        else:
            sha_b = subprocess.check_output(
                ["git", "rev-parse", args.group_b_ref], cwd=ROOT, text=True
            ).strip()
            src_loc_b = scan_source_loc(dir_b, "src/kernel")
        static_metrics["b"] = {
            "ref": args.group_b_ref,
            "commit": sha_b,
            "kernel_source": src_loc_b,
            "user_srv_source": {"files": 0, "lines": 0, "header_files": 0, "header_lines": 0},
            "elf": {arch: inspect_kernel_elf(dir_b, arch) for arch in arches},
        }
        group_dirs["b"] = dir_b
        group_commits["b"] = sha_b

    if "c" in groups:
        sha_c = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
        targets_c = ["kernel/kernel"] if suites == {"static"} else ["kernel/kernel", "fs.img"]
        need_build_c = not args.skip_build_c or any(
            not (ROOT / "build" / arch / "kernel" / "kernel").is_file()
            or (
                "fs.img" in targets_c
                and not (ROOT / "build" / arch / "fs.img").is_file()
            )
            for arch in arches
        )
        if need_build_c:
            build_group_tree(ROOT, arches, targets_c)
        static_metrics["c"] = {
            "ref": "HEAD",
            "commit": sha_c,
            "kernel_source": scan_source_loc(ROOT, "src/kernel"),
            "user_srv_source": scan_source_loc(ROOT, "src/user/srv"),
            "elf": {arch: inspect_kernel_elf(ROOT, arch) for arch in arches},
        }
        group_dirs["c"] = ROOT
        group_commits["c"] = sha_c

    merged_static = dict(prev_report.get("static", {}))
    merged_static.update(static_metrics)
    merged_commits = dict(prev_report.get("config", {}).get("commits", {}))
    merged_commits.update(group_commits)
    merged_runtime: dict[str, dict[str, Any]] = {}
    for g_key, g_val in prev_report.get("runtime", {}).items():
        merged_runtime[g_key] = {a_key: dict(a_val) for a_key, a_val in g_val.items()}
    for g in groups:
        g_map = merged_runtime.setdefault(g, {})
        for arch in arches:
            g_map.setdefault(arch, {})

    report: dict[str, Any] = {
        "host": {**detect_host_info(), "idle_gate": idle_gate.summary()},
        "config": {
            "groups": sorted(set(prev_report.get("config", {}).get("groups", [])) | set(groups)),
            "arches": sorted(set(prev_report.get("config", {}).get("arches", [])) | set(arches)),
            "suites": sorted(set(prev_report.get("config", {}).get("suites", [])) | suites),
            "trials": args.trials,
            "long_trials": args.long_trials,
            "commits": merged_commits,
        },
        "static": merged_static,
        "runtime": merged_runtime,
    }

    def save_checkpoint() -> None:
        report["host"]["idle_gate"] = idle_gate.summary()
        tmp_json = out_path.with_suffix(".json.tmp")
        tmp_json.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
        tmp_json.replace(out_path)

    save_checkpoint()

    # Execute runtime suites strictly sequentially (JOBS=1)
    try:
        for g in groups:
            tdir = group_dirs[g]
            for arch in arches:
                g_res = report["runtime"][g][arch]
                if "macro" in suites or "macro_boot_vfs" in suites or "usertests" in suites:
                    def _on_macro(val: dict[str, Any], target: dict[str, Any] = g_res) -> None:
                        target["macro"] = dict(val)
                        save_checkpoint()

                    g_res["macro"] = run_macro_suite(
                        tdir,
                        g,
                        arch,
                        trials=args.trials,
                        long_trials=args.long_trials,
                        idle_gate=idle_gate,
                        run_boot_vfs=("macro" in suites or "macro_boot_vfs" in suites),
                        run_usertests=("macro" in suites or "usertests" in suites),
                        skip_completed=args.skip_completed,
                        existing=g_res.get("macro"),
                        on_progress=_on_macro,
                    )
                    save_checkpoint()
                for mb_mode, mb_to in (
                    ("ipc", 300.0),
                    ("tax", 300.0),
                    ("proc", 300.0),
                    ("fs", 600.0),
                ):
                    if mb_mode in suites:
                        cur_mb = g_res.get(mb_mode)
                        if args.skip_completed and cur_mb and "_partial_trials" not in cur_mb:
                            log(f"[{g}:{arch}] skipping already-completed {mb_mode}")
                        else:
                            def _on_mb(
                                val: dict[str, Any],
                                target: dict[str, Any] = g_res,
                                key: str = mb_mode,
                            ) -> None:
                                target[key] = dict(val)
                                save_checkpoint()

                            g_res[mb_mode] = run_microbench_mode(
                                tdir,
                                g,
                                arch,
                                mb_mode,
                                trials=args.trials,
                                idle_gate=idle_gate,
                                cpus=3,
                                timeout_sec=mb_to,
                                existing=cur_mb,
                                on_progress=_on_mb,
                            )
                            save_checkpoint()
                if "smp" in suites:
                    smp_res: dict[str, Any] = dict(g_res.get("smp", {}))
                    g_res["smp"] = smp_res
                    for cpus in smp_cpus:
                        ckey = f"cpus_{cpus}"
                        cur_smp = smp_res.get(ckey)
                        if args.skip_completed and cur_smp and "_partial_trials" not in cur_smp:
                            log(f"[{g}:{arch}] skipping already-completed smp.{ckey}")
                            continue

                        def _on_smp(
                            val: dict[str, Any],
                            target: dict[str, Any] = smp_res,
                            key: str = ckey,
                        ) -> None:
                            target[key] = dict(val)
                            save_checkpoint()

                        smp_res[ckey] = run_microbench_mode(
                            tdir,
                            g,
                            arch,
                            "smp",
                            trials=args.trials,
                            idle_gate=idle_gate,
                            cpus=cpus,
                            timeout_sec=600.0,
                            existing=cur_smp,
                            on_progress=_on_smp,
                        )
                        save_checkpoint()
                if g == "c" and "mttr" in suites:
                    def _on_mttr(val: dict[str, Any], target: dict[str, Any] = g_res) -> None:
                        target["mttr"] = dict(val)
                        save_checkpoint()

                    g_res["mttr"] = run_clean_boot_mttr(
                        tdir,
                        arch,
                        trials=args.trials,
                        idle_gate=idle_gate,
                        only_targets=mttr_subset,
                        skip_completed=args.skip_completed,
                        existing=g_res.get("mttr"),
                        on_progress=_on_mttr,
                    )
                    save_checkpoint()
                if g == "c" and "special" in suites:
                    def _on_special(val: dict[str, Any], target: dict[str, Any] = g_res) -> None:
                        target["special"] = dict(val)
                        save_checkpoint()

                    g_res["special"] = run_special_microkernel_suites(
                        tdir,
                        arch,
                        trials=args.trials,
                        long_trials=args.long_trials,
                        idle_gate=idle_gate,
                        only_targets=special_subset,
                        skip_completed=args.skip_completed,
                        existing=g_res.get("special"),
                        on_progress=_on_special,
                    )
                    save_checkpoint()
    except HostBusyError as exc:
        save_checkpoint()
        log(f"[idle-gate] Checkpointed partial results to {out_path} and exiting 75: {exc}")
        return 75

    save_checkpoint()
    log(f"Benchmark sweep complete! Saved JSON report to {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
