#!/usr/bin/env bash
set -euo pipefail
ARCH="${ARCH:-riscv}"
make -C src ARCH="$ARCH" kernel/kernel fs.img
LOG="/tmp/repro_13_${ARCH}.log"
CMDS="/tmp/repro_13.cmds"
printf "repro_13\n" > "$CMDS"
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_13_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS" \
  --log "$LOG" \
  --cpus 1 \
  --prompt-wait \
  --cmd-timeout 30 \
  --expect "ITABLE_CONSISTENT_OK" \
  --reject "BUG_REPRODUCED" \
  --live
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "[repro_13] CONFIRMED: xv6fsd itable[] diverged from disk on aborted WAL (rc=$rc), log=$LOG"
  exit 1
fi
exit 0
