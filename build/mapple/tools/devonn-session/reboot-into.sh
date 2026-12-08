#!/bin/bash
# reboot-into.sh IMG JSON TAG: reboot the phone over the link (or expect it on START), boot IMG, restart linkd logging.
set -u
S=${SCRATCH:-/tmp/mios-scratch}
cd ~/open-mapple
IMG=$1 JSON=$2 TAG=$3
if ! fastboot devices | grep -q fastboot; then
	# only through a running linkd: writing to the FIFO with no reader would block forever
	if [ -p $S/linkin ] && pgrep -f "linkd.py" >/dev/null; then
		( echo reboot > $S/linkin ) & w=$!; sleep 5; kill $w 2>/dev/null
	else
		echo "no running linkd: put the phone on START (hold Power + Volume Down)"
	fi
	sleep 3
fi
pkill -f linkd.py; pkill -f "mapple-link.py"; sleep 1
for i in $(seq 1 60); do fastboot devices | grep -q fastboot && break; sleep 2; done
fastboot devices | grep -q fastboot || { echo "no fastboot after 120 s"; exit 1; }
sleep 2
d=evidence/boot-$(date -u +%Y%m%dT%H%M%SZ)-$TAG; mkdir -p $d
EVIDENCE=$d device/motorola/devonn/tools/devonn-fastboot.sh boot $IMG $JSON > $d/fastboot.log 2>&1 || { tail -3 $d/fastboot.log; exit 1; }
for i in $(seq 1 30); do fastboot devices | grep -q fastboot && break; sleep 2; done
fastboot continue >/dev/null 2>&1
L=evidence/usblink-$(date -u +%Y%m%dT%H%M%SZ)-$TAG.log; echo $L > $S/usblog.path
sleep 15
for i in $(seq 1 90); do ioreg -p IOUSB -l -w0 | grep -q '"idVendor" = 4617' && break; sleep 2; done
rm -f $S/linkin; mkfifo $S/linkin; : > $S/linkout.txt
nohup env DYLD_LIBRARY_PATH=/opt/homebrew/lib $S/venv/bin/python -I $S/linkd.py $L $S/linkin $S/linkout.txt > $S/linkd.err 2>&1 &
echo "booted $IMG, log $L"
