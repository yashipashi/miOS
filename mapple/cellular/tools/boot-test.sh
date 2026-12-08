#!/bin/bash
set -eu
cd $HOME/open-mapple
o=out/target/product/devonn
export EVIDENCE="$PWD/evidence/codex-modem/$1"
mkdir -p "$EVIDENCE"
cp "$o/boot.img" "$EVIDENCE/boot.img"
cp "$o/boot.json" "$EVIDENCE/boot.json"
await_fastboot() {
  for ((i=0; i<240; i++)); do
    if fastboot devices | grep -q fastboot; then return 0; fi
    sleep 1
  done
  return 1
}
await_fastboot
device/motorola/devonn/tools/devonn-fastboot.sh boot "$EVIDENCE/boot.img" "$EVIDENCE/boot.json"
sleep 3
await_fastboot
fastboot continue
exec env DYLD_LIBRARY_PATH=/opt/homebrew/lib PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1 ${SCRATCH:-/tmp/mios-scratch}/venv/bin/python -Bu mapple/cellular/tools/phone-console.py "$EVIDENCE/console.log"
