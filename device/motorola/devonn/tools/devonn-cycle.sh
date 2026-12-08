#!/bin/bash
# One unattended test boot: film the phone, write a test image with devonn-fastboot.sh (the only writer), boot it once
# with `fastboot continue`, and wait for the phone to come back to the bootloader's START screen by itself.
# Needs the Motorola UTAG bootmode=fastboot (`fastboot oem config bootmode fastboot`; undo with `... bootmode ""`):
# then every reset lands on START, and the kernel's mi_panicfb=N resets N seconds after a panic. (Writing boot mode 3
# to the watchdog's NONRST2, Android's "reboot bootloader", was tried on 23 Nov 2026: this LK ignores it.)
#
#   devonn-cycle.sh OUT/boot.img OUT/boot.json
#
# Environment: CAMERA=<avfoundation index> (default 0; `ffmpeg -f avfoundation -list_devices true -i ""` lists them),
# WAIT=<seconds to wait for START> (default 300), FASTBOOT=path, EVIDENCE=dir (default ./evidence/cycle-<UTC time>).
#
# Leaves in EVIDENCE: screen.mp4 only with KEEP_VIDEO=1, frames/ (one frame a second), boot/ (devonn-fastboot.sh's evidence)
# and cycle.json (whether, and after how long, the phone was back at START). Exit 0 back at START, 3 if it never came
# back (then hold Power + Volume Down).
set -euo pipefail
FB=${FASTBOOT:-fastboot}
img=${1:?boot.img}; json=${2:?boot.json}
here=$(cd "$(dirname "$0")" && pwd)
EV=${EVIDENCE:-evidence/cycle-$(date -u +%Y%m%dT%H%M%SZ)}
WAIT=${WAIT:-300}
mkdir -p "$EV/frames"
now() { date -u +%Y-%m-%dT%H:%M:%SZ; }
# LK's USB stays enumerated while XNU runs (nobody answers), so `fastboot devices` is not proof: ask LK something.
at_start() { perl -e 'alarm 5; exec @ARGV' "$FB" getvar product 2>&1 | grep -q '^product: devonn'; }

ffmpeg -hide_banner -loglevel error -f avfoundation -pixel_format uyvy422 -framerate 30 -i "${CAMERA:-0}:none" \
	-t $((WAIT + 120)) -c:v libx264 -preset ultrafast -crf 18 -y "$EV/screen.mp4" </dev/null &
rec=$!
stop_rec() { kill -INT "$rec" 2>/dev/null || true; wait "$rec" 2>/dev/null || true; }
trap stop_rec EXIT
sleep 2
kill -0 "$rec" 2>/dev/null || { echo "devonn-cycle: the camera did not start (CAMERA=${CAMERA:-0})" >&2; exit 1; }

t0=$(date +%s)
EVIDENCE="$EV/boot" "$here/devonn-fastboot.sh" boot "$img" "$json"
# With bootmode=fastboot the reboot after the write lands on START again; from there boot boot_b once.
for _ in $(seq 1 60); do sleep 1; at_start && break; done
at_start || { echo "devonn-cycle: not back at START after the write (is UTAG bootmode=fastboot set?)" >&2; exit 1; }
sleep 1
"$FB" continue
t0=$(date +%s)

# First the phone leaves fastboot (it restarts into the test image), then it has to come back.
left=0; back=0
while [ $(( $(date +%s) - t0 )) -lt "$WAIT" ]; do
	if [ "$left" = 0 ]; then at_start || left=1
	elif at_start; then back=1; break
	fi
	sleep 2
done
secs=$(( $(date +%s) - t0 ))
sleep 2
stop_rec; trap - EXIT
ffmpeg -hide_banner -loglevel error -i "$EV/screen.mp4" -vf fps=1 -q:v 4 "$EV/frames/%04d.jpg" || true
[ "${KEEP_VIDEO:-0}" = 1 ] || rm -f "$EV/screen.mp4"          # frames are enough; keeps evidence/ small
printf '{"time_utc": "%s", "image_sha256": "%s", "back_at_start": %s, "seconds": %s, "frames": %s}\n' \
	"$(now)" "$(shasum -a 256 "$img" | cut -d' ' -f1)" "$([ $back = 1 ] && echo true || echo false)" "$secs" \
	"$(ls "$EV/frames" | wc -l | tr -d ' ')" > "$EV/cycle.json"
cat "$EV/cycle.json"
echo "evidence: $EV"
[ "$back" = 1 ] || { echo "devonn-cycle: not back at START after ${WAIT}s: hold Power + Volume Down" >&2; exit 3; }
