#!/bin/bash
# stage-md-etc.sh [VENDOR_ROOT]: the modem's R: (/vendor/etc/md) and T: (/vendor/etc/mdota) as one ustar archive for
# the in-kernel ccci_fs server (mt6855_ccci_fs.c loads /private/var/mobile/Library/mdfs/vendor-md.tar at MD boot).
# VENDOR_ROOT is an extracted stock vendor partition (default: the session's dl/vx). Output:
# stock/devonn-md-etc/vendor-md.tar. Push it with
#   build/mapple/tools/mapple-link.py push stock/devonn-md-etc/vendor-md.tar /private/var/mobile/Library/mdfs/vendor-md.tar
set -e
V=${1:-${SCRATCH:-/tmp/mios-scratch}/dl/vx}
OUT="$(cd "$(dirname "$0")/../.." && pwd)/stock/devonn-md-etc"
mkdir -p "$OUT"
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
[ -d "$V/etc/md" ] && cp -R "$V/etc/md" "$STAGE/R"
[ -d "$V/etc/mdota" ] && cp -R "$V/etc/mdota" "$STAGE/T"
[ -d "$STAGE/R" ] || [ -d "$STAGE/T" ] || { echo "no etc/md or etc/mdota under $V"; exit 1; }
(cd "$STAGE" && COPYFILE_DISABLE=1 tar --format ustar --uid 0 --gid 0 -cf "$OUT/vendor-md.tar" $(ls -d R T 2>/dev/null))
echo "$OUT/vendor-md.tar: $(tar -tf "$OUT/vendor-md.tar" | grep -vc '/$') files, $(wc -c < "$OUT/vendor-md.tar") bytes"
