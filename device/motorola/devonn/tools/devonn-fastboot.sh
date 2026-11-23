#!/bin/bash
# The only program in this port that writes to the phone. It talks to the phone's own fastboot (LK, "START" screen)
# and writes nothing but boot_b and userdata, each only after the preflight below passes; every step is recorded as
# JSON in an evidence folder, in the format of the earlier devonn runs (preflight.json, boot-write.json, ...).
#
#   devonn-fastboot.sh preflight
#   devonn-fastboot.sh boot   OUT/boot.img [OUT/boot.json]   write boot_b (the report from mka must match), reboot
#   devonn-fastboot.sh root   OUT/root.img                   write userdata (ERASES what is there), then stay at START
#   devonn-fastboot.sh restore-boot STOCK_BOOT.img           write the stock boot_b back, stay at START
#
# Environment: EVIDENCE=dir (default ./evidence/<command>-<UTC time>), FASTBOOT=path, DRY_RUN=1 (print the writes,
# do none), I_KNOW_USERDATA_IS_ERASED=1 (required by `root`).
#
# The preflight: exactly one fastboot device; product devonn; sku XT2311-3; securestate flashing_unlocked;
# current-slot b; is-userspace no (LK's fastboot, not fastbootd); partition-size:boot_b 0x0000000004000000.
# LK on this phone has no working `fastboot boot` (its handler answers "not implemented"): a test image has to be
# written to boot_b, and the way back is restore-boot. Never `fastboot erase` or `flashall` on this phone: the
# firmware's own flash scripts erase nvdata.
set -euo pipefail
FB=${FASTBOOT:-fastboot}
STOCK_BOOT_SHA256=bf6076f3100aa3f7e759d7a100aa678ac3018eb498d66dd51c4b6fb07b9bba4c   # U1TOS34.1-157-5-4 boot.img
cmd=${1:-}
[ -n "$cmd" ] || { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
shift

now() { date -u +%Y-%m-%dT%H:%M:%SZ; }
sha() { if command -v shasum >/dev/null; then shasum -a 256 "$1"; else sha256sum "$1"; fi | cut -d' ' -f1; }
jstr() { python3 -c 'import json,sys; print(json.dumps(sys.argv[1]))' "$1"; }
EV=${EVIDENCE:-evidence/$cmd-$(date -u +%Y%m%dT%H%M%SZ)}
mkdir -p "$EV"
die() { echo "devonn-fastboot: $*" >&2; printf '{"time_utc": "%s", "refused": %s}\n' "$(now)" "$(jstr "$*")" > "$EV/refused.json"; exit 1; }

getvar() {	# fastboot prints "name: value" on stderr
	"$FB" getvar "$1" 2>&1 | sed -n "s/^$1: //p" | head -1 | tr -d '\r'
}

preflight() {
	local n
	n=$("$FB" devices 2>/dev/null | grep -c 'fastboot$' || true)
	[ "$n" = 1 ] || die "need exactly one phone in fastboot mode, found $n"
	local product sku secure slot user size
	product=$(getvar product) sku=$(getvar sku) secure=$(getvar securestate) slot=$(getvar current-slot)
	user=$(getvar is-userspace) size=$(getvar partition-size:boot_b)
	cat > "$EV/preflight.json" <<EOF
{
  "time_utc": "$(now)",
  "target": {
    "product": $(jstr "$product"),
    "sku": $(jstr "$sku"),
    "securestate": $(jstr "$secure"),
    "current-slot": $(jstr "$slot"),
    "is-userspace": $(jstr "$user"),
    "partition-size:boot_b": $(jstr "$size")
  }
}
EOF
	[ "$product" = devonn ] || die "product is '$product', not devonn"
	[ "$sku" = XT2311-3 ] || die "sku is '$sku', not XT2311-3"
	[ "$secure" = flashing_unlocked ] || die "securestate is '$secure', not flashing_unlocked"
	[ "$slot" = b ] || die "current slot is '$slot', not b"
	[ "$user" = no ] || die "this is fastbootd (is-userspace '$user'); reboot to the bootloader's START screen"
	[ "$size" = 0x0000000004000000 ] || die "boot_b is '$size' bytes, not 64 MiB"
	echo "preflight: devonn XT2311-3, unlocked, slot b, LK fastboot, boot_b 64 MiB"
}

run() {	# run NAME fastboot-args...: one recorded step
	local name=$1; shift
	if [ "${DRY_RUN:-0}" = 1 ]; then
		echo "DRY_RUN: $FB $*"
		printf '{"time_utc": "%s", "dry_run": true, "command": %s}\n' "$(now)" "$(jstr "$FB $*")" > "$EV/$name.json"
		return 0
	fi
	local out rc=0
	out=$("$FB" "$@" 2>&1) || rc=$?
	printf '{"time_utc": "%s", "command": %s, "returncode": %d, "output": %s}\n' "$(now)" "$(jstr "$FB $*")" "$rc" \
		"$(jstr "$out")" > "$EV/$name.json"
	echo "$out"
	[ "$rc" = 0 ] || die "$name failed (returncode $rc)"
}

check_boot_image() {	# a boot image this port made: header v4, fits boot_b; with its report, the same bytes
	local img=$1 report=${2:-}
	[ -f "$img" ] || die "no $img"
	python3 - "$img" <<'EOF' || die "$img is not a v4 Android boot image under 64 MiB"
import struct, sys
d = open(sys.argv[1], 'rb').read(4096)
sz = __import__('os').path.getsize(sys.argv[1])
ok = d[:8] == b'ANDROID!' and struct.unpack_from('<I', d, 40)[0] == 4 and sz <= 0x4000000
sys.exit(0 if ok else 1)
EOF
	if [ -n "$report" ]; then
		local want
		want=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["boot_image_sha256"])' "$report")
		[ "$(sha "$img")" = "$want" ] || die "$img does not match $report (rebuilt since?)"
	fi
}

case $cmd in
preflight)
	preflight ;;
boot)
	img=${1:?boot.img}; report=${2:-}
	check_boot_image "$img" "$report"
	preflight
	run boot-write flash boot_b "$img"
	run boot-reboot reboot
	cat > "$EV/state.json" <<EOF
{
  "time_utc": "$(now)",
  "image_sha256": "$(sha "$img")",
  "boot_write_completed": true,
  "reboot_requested": true,
  "screen_result_pending": true,
  "physical_gui_verified": false
}
EOF
	echo "boot_b written; the phone is restarting. Photograph the screen. To get back: hold Power + Volume Down until"
	echo "the START screen, then: $0 restore-boot <stock boot.img> (or the next test image)." ;;
root)
	img=${1:?root.img}
	[ -f "$img" ] || die "no $img"
	[ "${I_KNOW_USERDATA_IS_ERASED:-0}" = 1 ] ||
		die "root replaces all of userdata (now: the earlier test roots). Set I_KNOW_USERDATA_IS_ERASED=1 to go on"
	head -c 4 "$img" | od -An -tx1 | grep -q '3a ff 26 ed' || die "$img is not an Android sparse image (mka rootsparse)"
	preflight
	run root-write flash userdata "$img"
	printf '{"time_utc": "%s", "root_sha256": "%s", "userdata_written": true}\n' "$(now)" "$(sha "$img")" > "$EV/state.json"
	echo "userdata holds the root now; the phone stays at START." ;;
restore-boot)
	img=${1:?stock boot.img}
	[ -f "$img" ] || die "no $img"
	[ "$(sha "$img")" = "$STOCK_BOOT_SHA256" ] || [ "${ALLOW_OTHER_STOCK:-0}" = 1 ] ||
		die "$img is not the U1TOS34.1-157-5-4 boot.img ($STOCK_BOOT_SHA256); ALLOW_OTHER_STOCK=1 for another"
	preflight
	run boot-write flash boot_b "$img"
	printf '{"time_utc": "%s", "stock_boot_sha256": "%s", "restored": true}\n' "$(now)" "$(sha "$img")" > "$EV/state.json"
	echo "stock boot_b restored; the phone stays at START (userdata is not Android's any more: Android will not start)." ;;
*)
	die "unknown command $cmd (preflight, boot, root, restore-boot)" ;;
esac
echo "evidence: $EV"
