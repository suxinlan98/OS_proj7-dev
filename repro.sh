#!/usr/bin/env bash
set -euo pipefail
ARCH="${ARCH:-riscv}"
make -C src ARCH="$ARCH" kernel/kernel fs.img
LOG="/tmp/repro_02_${ARCH}.log"
CMDS="/tmp/repro_02.cmds"
printf "repro_02\necho REPRO02_DONE\n" > "$CMDS"
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_02_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS" \
  --log "$LOG" \
  --cpus 3 \
  --prompt-wait \
  --cmd-timeout 60 \
  --expect "NO_ABA_OBSERVED" \
  --reject "BUG_REPRODUCED" \
  --live
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "[repro_02] CONFIRMED: ep->gen ABA reproduced (rc=$rc), log=$LOG"
  exit 1
fi
exit 0
