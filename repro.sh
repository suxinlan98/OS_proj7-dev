#!/usr/bin/env bash
set -euo pipefail
ARCH="${ARCH:-riscv}"
make -C src ARCH="$ARCH" kernel/kernel fs.img
LOG="/tmp/repro_14_${ARCH}.log"
CMDS="/tmp/repro_14.cmds"
printf "repro_14\n" > "$CMDS"
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_14_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS" \
  --log "$LOG" \
  --cpus 1 \
  --prompt-wait \
  --cmd-timeout 45 \
  --expect "IO_ERRORS_REPORTED_HONESTLY" \
  --reject "BUG_REPRODUCED_ZERO_READ" \
  --reject "BUG_REPRODUCED_TRUNC" \
  --live
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "[repro_14] CONFIRMED: ext2d zero-filled fake read & O_TRUNC swallowing EIPC_DEAD reproduced (rc=$rc), log=$LOG"
  exit 1
fi
exit 0
