#!/usr/bin/env bash
set -euo pipefail
ARCH="${ARCH:-riscv}"
make -C src ARCH="$ARCH" kernel/kernel fs.img

LOG_1="/tmp/repro_10_run_${ARCH}.log"
CMDS_1="/tmp/repro_10_1.cmds"
printf "repro_10\n" > "$CMDS_1"
# Boot 1: crash-loop uartd and persist report to /repro10.out (no prompt after uartd dies).
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_10_run_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS_1" \
  --log "$LOG_1" \
  --cpus 1 \
  --step-wait 12 \
  --live >/dev/null 2>&1

# Boot 2: read persisted report from /repro10.out on clean boot.
LOG_2="/tmp/repro_10_read_${ARCH}.log"
CMDS_2="/tmp/repro_10_2.cmds"
printf "cat /repro10.out\n" > "$CMDS_2"
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_10_read_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS_2" \
  --log "$LOG_2" \
  --cpus 1 \
  --prompt-wait \
  --cmd-timeout 30 \
  --expect "REPORT_COMPLETE" \
  --reject "BUG_REPRODUCED_WRITE" \
  --reject "BUG_REPRODUCED_READ" \
  --live
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "[repro_10] CONFIRMED: consoled fake write success & permanent read(0) hang reproduced (rc=$rc), log=$LOG_2"
  exit 1
fi
exit 0
