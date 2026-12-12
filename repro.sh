#!/usr/bin/env bash
set -euo pipefail
ARCH="${ARCH:-riscv}"
make -C src ARCH="$ARCH" kernel/kernel fs.img
LOG="/tmp/repro_09_${ARCH}.log"
CMDS="/tmp/repro_09.cmds"
printf "repro_09\n" > "$CMDS"
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_09_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS" \
  --log "$LOG" \
  --cpus 1 \
  --prompt-wait \
  --cmd-timeout 30 \
  --expect "PIPE_COMPLETED_OK" \
  --reject "BUG_REPRODUCED" \
  --live
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "[repro_09] CONFIRMED: vfsd pipe >2*PIPESIZE deadlock reproduced (rc=$rc), log=$LOG"
  exit 1
fi
exit 0
