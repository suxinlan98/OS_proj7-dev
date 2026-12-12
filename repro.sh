#!/usr/bin/env bash
set -euo pipefail
ARCH="${ARCH:-riscv}"
make -C src ARCH="$ARCH" kernel/kernel fs.img
LOG="/tmp/repro_07_${ARCH}.log"
CMDS="/tmp/repro_07.cmds"
printf "repro_07\n" > "$CMDS"
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_07_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS" \
  --log "$LOG" \
  --cpus 1 \
  --prompt-wait \
  --cmd-timeout 30 \
  --expect "KEXEC_CANCELLED_OK" \
  --reject "BUG_REPRODUCED" \
  --live
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "[repro_07] CONFIRMED: post-exec binary accessed/overwrote pre-exec caller grant (rc=$rc), log=$LOG"
  exit 1
fi
exit 0
