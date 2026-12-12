#!/usr/bin/env bash
set -euo pipefail
ARCH="${ARCH:-riscv}"
make -C src ARCH="$ARCH" kernel/kernel fs.img
LOG="/tmp/repro_11_${ARCH}.log"
CMDS="/tmp/repro_11.cmds"
printf "repro_11\n" > "$CMDS"
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_11_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS" \
  --log "$LOG" \
  --cpus 2 \
  --step-wait 8 \
  --reject "panic: init exiting" \
  --reject "init: fork failed" \
  --live
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "[repro_11] CONFIRMED: unprivileged user process panicked kernel via init fork() failure (rc=$rc), log=$LOG"
  exit 1
fi
exit 0
