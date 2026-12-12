#!/usr/bin/env bash
set -euo pipefail
# LoongArch PCI-specific bug
ARCH="${ARCH:-loongarch}"
make -C src ARCH="$ARCH" kernel/kernel fs.img
LOG="/tmp/repro_03_${ARCH}.log"
CMDS="/tmp/repro_03.cmds"
printf "repro_03\necho REPRO03_DONE\n" > "$CMDS"
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_03_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS" \
  --log "$LOG" \
  --cpus 1 \
  --prompt-wait \
  --cmd-timeout 45 \
  --expect "REPRO03_DONE" \
  --reject "BUG_REPRODUCED" \
  --live
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "[repro_03] CONFIRMED: LoongArch PCI_CMD_MASTER enabled before device reset (rc=$rc), log=$LOG"
  exit 1
fi
exit 0
