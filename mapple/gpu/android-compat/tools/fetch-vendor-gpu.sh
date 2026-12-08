#!/bin/bash
# mapple android-compat: (re)extract the stock PowerVR userland into stock/devonn-vendor/gpu-root, the durable Android
# root the probes run against (/private/tmp is purged by macOS). Downloads the stock firmware (~3 GB, public mirror),
# carves the vendor partition out of super.img, keeps the GPU closure only. Needs fsck.erofs (Homebrew erofs-utils).
# libc++.so (Android 13, system image) comes from the public devonn dump.
set -e
top="$(cd "$(dirname "$0")/../../../.." && pwd)"
G="$top/stock/devonn-vendor/gpu-root"
W="${TMPDIR:-/tmp}/mapple-vendor-$$"; mkdir -p "$W" "$G/vendor/lib64/hw/mt6855" "$G/vendor/lib64/mt6855" \
  "$G/vendor/lib64/egl/mt6855" "$G/system/lib64"
cd "$W"
U='https://mirrors.lolinet.com/firmware/lenomola/2023/devonn/official/RETUS/XT2311-3_DEVONN_RETUS_14_U1TOS34.1-157-5-4_subsidy-DEFAULT_regulatory-DEFAULT_cid50_CFC.xml.zip'
curl -fsSL -o stock.zip "$U"
unzip -o -q stock.zip 'super.img_sparsechunk.*'
# sparse chunks -> raw super, then the vendor partition (offset/size from the super metadata of this build)
python3 -I "$top/mapple/gpu/android-compat/tools/sparse2raw.py" super.raw $(ls super.img_sparsechunk.* | sort -t. -k3 -n)
dd if=super.raw of=vendor.img bs=1m skip=$((0x11d400000>>20)) count=661 2>/dev/null
mkdir vx && fsck.erofs --extract=vx vendor.img >/dev/null 2>&1 || true
cp vx/lib64/hw/mt6855/{vulkan.mtk,gralloc.rogue}.so "$G/vendor/lib64/hw/mt6855/"
for f in libsrv_um libusc libufwriter libPVRMtkutils libIMGegl libmpvr libPVROCL libPVRScopeServices libgpudataproducer; do
  cp "vx/lib64/mt6855/$f.so" "$G/vendor/lib64/mt6855/" || true
done
cp vx/lib64/egl/mt6855/*.so "$G/vendor/lib64/egl/mt6855/"
cp vx/build.prop "$G/vendor/build.prop"
curl -fsSL -o "$G/system/lib64/libc++.so" \
  'https://dumps.tadiphone.dev/dumps/motorola/devonn/plain/system/system/lib64/libc++.so?h=user-13-T1TO33.33-45-bc3b40-release-keys'
cd "$G/vendor/lib64/hw" && for f in mt6855/*.so; do ln -sf "$f" "$(basename "$f")"; done
cd "$G/vendor/lib64" && for f in mt6855/*.so; do ln -sf "$f" "$(basename "$f")"; done
cd "$G/vendor/lib64/egl" && for f in mt6855/*.so; do ln -sf "$f" "$(basename "$f")"; done
rm -rf "$W"
du -sh "$G"
