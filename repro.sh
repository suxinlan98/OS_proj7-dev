#!/usr/bin/env bash
set -euo pipefail
ARCH="${ARCH:-riscv}"
make -C src ARCH="$ARCH" kernel/kernel fs.img

LOG_A="/tmp/repro_04_xv6fsd_${ARCH}.log"
CMDS_A="/tmp/repro_04_a.cmds"
printf "repro_04 xv6fsd\n" > "$CMDS_A"
set +e
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_04_xv6fsd_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS_A" \
  --log "$LOG_A" \
  --cpus 1 \
  --prompt-wait \
  --cmd-timeout 30 \
  --expect "XV6FSD_RECOVERED_OK" \
  --reject "BUG_REPRODUCED_XV6FSD" \
  --live
rc_a=$?

LOG_B="/tmp/repro_04_vfsd_${ARCH}.log"
CMDS_B="/tmp/repro_04_b.cmds"
printf "repro_04 vfsd\necho AFTER_VFSD\n" > "$CMDS_B"
ARCH="$ARCH" python3 tests/runner/run_qemu_case.py \
  --case "repro_04_vfsd_${ARCH}" \
  --xv6-dir src \
  --commands "$CMDS_B" \
  --log "$LOG_B" \
  --cpus 1 \
  --prompt-wait \
  --cmd-timeout 15 \
  --expect "VFSD_RECOVERED_OK" \
  --live
rc_b=$?
set -e

echo "[repro_04] summary: xv6fsd_rc=$rc_a vfsd_rc=$rc_b"
if [ "$rc_a" -ne 0 ] && [ "$rc_b" -ne 0 ]; then
  echo "[repro_04] CONFIRMED: both xv6fsd and vfsd crash recoveries fail permanently!"
  exit 1
fi
exit 0
