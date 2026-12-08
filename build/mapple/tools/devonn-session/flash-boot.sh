#!/bin/bash
# flash-boot.sh BOOTDIR TAG : sync, enter LK fastboot (WDT NONRST2 low nibble=3), write boot_b via devonn-fastboot.sh, continue, restart linkd
set -u
D=$(cd "$(dirname "$0")" && pwd); R=$D/run; cd ~/open-mapple
B=$1 TAG=$2; PY=out/cellular-fix/venv/bin/python
if ! fastboot devices | grep -q fastboot; then
  $D/pr /private/var/root/mapple-dev/mstat sync >/dev/null
  v=$($D/pc 'peek 0x1c007024 1' 3 | grep -o ': *[0-9a-f]*' | head -1 | tr -dc '0-9a-f')
  [ -n "$v" ] || { echo "cannot read NONRST2"; exit 1; }
  nv=$(printf '0x%x' $(( (0x$v & ~0xf) | 3 ))); echo "NONRST2 0x$v -> $nv"
  $D/pc "poke 0x1c007024 $nv" 2 >/dev/null; ( echo reboot > $R/fifo ) & sleep 4
fi
pkill -f devonn-session/linkd.py; sleep 1
for i in $(seq 1 60); do fastboot devices | grep -q fastboot && break; sleep 2; done
fastboot devices | grep -q fastboot || { echo "no fastboot after 120 s"; exit 1; }
EV=evidence/boot-$(date -u +%Y%m%dT%H%M%SZ)-$TAG; mkdir -p $EV
EVIDENCE=$EV device/motorola/devonn/tools/devonn-fastboot.sh boot $B/boot.img $B/boot.json > $EV/fastboot.log 2>&1 || { tail -5 $EV/fastboot.log; exit 1; }
for i in $(seq 1 30); do fastboot devices | grep -q fastboot && break; sleep 2; done
fastboot continue >/dev/null 2>&1
for i in $(seq 1 120); do ioreg -p IOUSB -l -w0 | grep -q '"idVendor" = 4617' && break; sleep 2; done
rm -f $R/fifo; mkfifo $R/fifo
nohup $PY $D/linkd.py evidence/claude-$TAG.log $R/fifo $R/out > $R/linkd.err 2>&1 &
sed -i '' "s#^L=.*#L=~/open-mapple/evidence/claude-$TAG.log#" $D/pr
echo "booted $B ($TAG), log evidence/claude-$TAG.log"
