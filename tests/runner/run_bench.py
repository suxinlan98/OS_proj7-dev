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

    def __enter__(self) -> "QemuSession":
        self.tmp_img = copy_temp_fs_img(self.src_img, f"{self.label}-{self.arch}")
        cmd = make_qemu_cmd(self.tree_dir, self.arch, self.cpus, self.tmp_img)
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

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        if self.proc is not None:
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
) -> dict[str, Any]:
    boot_sec: list[float] = []
    xv6_sec: list[float] = []
    xv6_ticks: list[str] = []
    ext2_sec: list[float] = []
    ext2_ticks: list[str] = []
    fat_sec: list[float] = []
    fat_ticks: list[str] = []

    for t in range(trials):
        log(f"[{group_id}:{arch}] macro boot + vfsbench trial {t + 1}/{trials}")
        with QemuSession(tree_dir, arch, cpus=3, label=f"{group_id}-macro-t{t + 1}") as sess:
            boot_sec.append(sess.boot_wall_ns / 1e9)

            out_x, ns_x = sess.run_cmd(
                "vfsbench /bench.tmp 3 128",
                timeout_sec=120.0,
                expect_substr="vfsbench: read",
            )
            mw = VFSBENCH_W_RE.search(out_x)
            mr = VFSBENCH_R_RE.search(out_x)
            if not mw or not mr:
                raise RuntimeError(f"failed to parse xv6fs vfsbench output:\n{out_x}")
            xv6_sec.append(ns_x / 1e9)
            xv6_ticks.append(f"{mw.group(1)}t/{mr.group(1)}t")

            sess.run_cmd("mkdir /mnt", timeout_sec=30.0)
            sess.run_cmd("mount ext2 /mnt", timeout_sec=30.0, expect_substr="mount: ext2")
            out_e, ns_e = sess.run_cmd(
                "vfsbench /mnt/bench.tmp 3 256",
                timeout_sec=180.0,
                expect_substr="vfsbench: read",
            )
            mw = VFSBENCH_W_RE.search(out_e)
            mr = VFSBENCH_R_RE.search(out_e)
            if not mw or not mr:
                raise RuntimeError(f"failed to parse ext2 vfsbench output:\n{out_e}")
            ext2_sec.append(ns_e / 1e9)
            ext2_ticks.append(f"{mw.group(1)}t/{mr.group(1)}t")

            sess.run_cmd("mkdir /fat", timeout_sec=30.0)
            sess.run_cmd("mount fat32 /fat", timeout_sec=30.0, expect_substr="mount: fat32")
            out_f, ns_f = sess.run_cmd(
                "vfsbench /fat/bench.tmp 3 256",
                timeout_sec=180.0,
                expect_substr="vfsbench: read",
            )
            mw = VFSBENCH_W_RE.search(out_f)
            mr = VFSBENCH_R_RE.search(out_f)
            if not mw or not mr:
                raise RuntimeError(f"failed to parse fat32 vfsbench output:\n{out_f}")
            fat_sec.append(ns_f / 1e9)
            fat_ticks.append(f"{mw.group(1)}t/{mr.group(1)}t")

    ut_sec: list[float] = []
    for t in range(long_trials):
        log(f"[{group_id}:{arch}] usertests -q trial {t + 1}/{long_trials}")
        with QemuSession(tree_dir, arch, cpus=3, label=f"{group_id}-ut-t{t + 1}") as sess:
            _, ns_u = sess.run_cmd(
                "usertests -q",
                timeout_sec=600.0,
                expect_substr="ALL TESTS PASSED",
            )
            ut_sec.append(ns_u / 1e9)

    return {
        "cold_boot_s": summarize_trials(boot_sec, 4),
        "cold_boot_ms": summarize_trials([v * 1000.0 for v in boot_sec], 2),
        "vfsbench_xv6fs_s": {**summarize_trials(xv6_sec, 4), "ticks": xv6_ticks},
        "vfsbench_ext2_s": {**summarize_trials(ext2_sec, 4), "ticks": ext2_ticks},
        "vfsbench_fat32_s": {**summarize_trials(fat_sec, 4), "ticks": fat_ticks},
        "usertests_q_s": summarize_trials(ut_sec, 4),
    }


def run_special_microkernel_suites(
    tree_dir: Path,
    arch: str,
    trials: int,
    long_trials: int,
) -> dict[str, Any]:
    specs = [
        ("ipctest", "ipctest", "=== ALL IPC TESTS PASSED! ===", long_trials, 240.0),
        ("svcrecovertest", "svcrecovertest", "svcrecovertest: ALL_OK", long_trials, 360.0),
        ("fscktest", "fscktest", "fscktest: ALL_OK [TOKEN:FSCK_SELF_HEAL_OK_6204]", trials, 120.0),
        ("ipcdemo", "ipcdemo", "[ipcdemo] SUMMARY mode=all ok=1", trials, 120.0),
    ]
    results: dict[str, Any] = {}
    for key, cmd, expect, n_trials, timeout_sec in specs:
        vals: list[float] = []
        for t in range(n_trials):
            log(f"[c:{arch}] {key} trial {t + 1}/{n_trials}")
            with QemuSession(tree_dir, arch, cpus=3, label=f"c-{key}-t{t + 1}") as sess:
                _, wall_ns = sess.run_cmd(cmd, timeout_sec=timeout_sec, expect_substr=expect)
                vals.append(wall_ns / 1e9)
        results[f"{key}_s"] = summarize_trials(vals, 4)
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
    cpus: int = 3,
    timeout_sec: float = 300.0,
) -> dict[str, Any]:
    trial_dicts: list[dict[str, dict[str, Any]]] = []
    for t in range(trials):
        log(f"[{group_id}:{arch}] microbench {mode} (CPUS={cpus}) trial {t + 1}/{trials}")
        with QemuSession(
            tree_dir, arch, cpus=cpus, label=f"{group_id}-mb-{mode}-c{cpus}-t{t + 1}"
        ) as sess:
            out, _ = sess.run_cmd(
                f"microbench {mode}",
                timeout_sec=timeout_sec,
                expect_substr=f"[MB] SUITE {mode} ok=1",
            )
            trial_dicts.append(parse_microbench_output(out, mode))
    return aggregate_microbench_trials(trial_dicts)


def run_clean_boot_mttr(
    tree_dir: Path,
    arch: str,
    trials: int,
) -> dict[str, Any]:
    """Run each MTTR service target from a brand-new, unpolluted QEMU boot."""
    all_targets: dict[str, Any] = {}
    for svc in MTTR_TARGETS:
        trial_dicts: list[dict[str, dict[str, Any]]] = []
        for t in range(trials):
            log(f"[c:{arch}] clean-boot mttr_one {svc} trial {t + 1}/{trials}")
            with QemuSession(
                tree_dir, arch, cpus=3, label=f"c-mttr-{svc}-t{t + 1}"
            ) as sess:
                out, _ = sess.run_cmd(
                    f"microbench mttr_one {svc}",
                    timeout_sec=120.0,
                    expect_substr="[MB] SUITE mttr_one ok=1",
                )
                trial_dicts.append(parse_microbench_output(out, "mttr_one"))
        agg = aggregate_microbench_trials(trial_dicts)
        all_targets.update(agg)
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
        help="comma list: all or static,macro,ipc,tax,proc,fs,smp,mttr,special",
    )
    parser.add_argument("--trials", type=int, default=3, help="trials per standard workload")
    parser.add_argument(
        "--long-trials",
        type=int,
        default=2,
        help="trials per long regression suite (usertests -q, ipctest, svcrecovertest)",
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
            static_metrics["a"] = {
                "ref": args.group_a_ref,
                "commit": sha_a,
                "kernel_source": scan_source_loc(dir_a, "src/kernel"),
                "user_srv_source": {"files": 0, "lines": 0, "header_files": 0, "header_lines": 0},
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

    out_path = Path(args.out_json).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)

    report: dict[str, Any] = {
        "host": detect_host_info(),
        "config": {
            "groups": groups,
            "arches": arches,
            "suites": sorted(suites),
            "trials": args.trials,
            "long_trials": args.long_trials,
            "commits": group_commits,
        },
        "static": static_metrics,
        "runtime": {g: {a: {} for a in arches} for g in groups},
    }

    def save_checkpoint() -> None:
        tmp_json = out_path.with_suffix(".json.tmp")
        tmp_json.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
        tmp_json.replace(out_path)

    save_checkpoint()

    # Execute runtime suites strictly sequentially (JOBS=1)
    for g in groups:
        tdir = group_dirs[g]
        for arch in arches:
            g_res = report["runtime"][g][arch]
            if "macro" in suites:
                g_res["macro"] = run_macro_suite(
                    tdir, g, arch, trials=args.trials, long_trials=args.long_trials
                )
                save_checkpoint()
            if "ipc" in suites:
                g_res["ipc"] = run_microbench_mode(
                    tdir, g, arch, "ipc", trials=args.trials, cpus=3
                )
                save_checkpoint()
            if "tax" in suites:
                g_res["tax"] = run_microbench_mode(
                    tdir, g, arch, "tax", trials=args.trials, cpus=3
                )
                save_checkpoint()
            if "proc" in suites:
                g_res["proc"] = run_microbench_mode(
                    tdir, g, arch, "proc", trials=args.trials, cpus=3
                )
                save_checkpoint()
            if "fs" in suites:
                g_res["fs"] = run_microbench_mode(
                    tdir, g, arch, "fs", trials=args.trials, cpus=3, timeout_sec=600.0
                )
                save_checkpoint()
            if "smp" in suites:
                smp_res: dict[str, Any] = {}
                g_res["smp"] = smp_res
                for cpus in (1, 2, 3, 4):
                    smp_res[f"cpus_{cpus}"] = run_microbench_mode(
                        tdir, g, arch, "smp", trials=args.trials, cpus=cpus, timeout_sec=600.0
                    )
                    save_checkpoint()
            if g == "c" and "mttr" in suites:
                g_res["mttr"] = run_clean_boot_mttr(tdir, arch, trials=args.trials)
                save_checkpoint()
            if g == "c" and "special" in suites:
                g_res["special"] = run_special_microkernel_suites(
                    tdir, arch, trials=args.trials, long_trials=args.long_trials
                )
                save_checkpoint()

    save_checkpoint()
    log(f"Benchmark sweep complete! Saved JSON report to {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
