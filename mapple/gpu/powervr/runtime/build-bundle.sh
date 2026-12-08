#!/bin/bash
# Build the app-owned renderer bundle and its independent public-API consumer.
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "usage: $0 (macosx|iphoneos) OUTPUT_DIR" >&2
    exit 2
fi
platform=$1
mkdir -p "$2"
output=$(cd "$2" && pwd)
source_dir=$(cd "$(dirname "$0")" && pwd)
cd "$source_dir"
case "$platform" in
    macosx)
        target=aarch64-apple-darwin
        shader_standard=macos-metal2.4
        flags=(-mmacosx-version-min=13.0)
        metadata="$output/MapplePVRRenderer.bundle/Contents"
        binaries="$metadata/MacOS"
        image_flags=(-bundle)
        ;;
    iphoneos)
        target=aarch64-apple-ios
        shader_standard=ios-metal2.4
        export IPHONEOS_DEPLOYMENT_TARGET=16.0
        flags=(-miphoneos-version-min=16.0)
        metadata="$output/Frameworks/MapplePVRRenderer.framework"
        binaries="$metadata"
        image_flags=(-dynamiclib -install_name @rpath/MapplePVRRenderer.framework/MapplePVRRenderer)
        ;;
    *) echo "unsupported SDK: $platform" >&2; exit 2 ;;
esac
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$output/rust-target}"
profile=${PROFILE:-release}
case "$profile" in
    release) cargo_profile=release;;
    debug) cargo_profile=dev;;
    *) echo "unsupported profile: $profile" >&2; exit 2;;
esac
cargo build --locked --target "$target" --profile "$cargo_profile"
mkdir -p "$binaries"
cp Info.plist "$metadata/Info.plist"
if [[ "$platform" == iphoneos ]]; then
    plutil -replace CFBundlePackageType -string FMWK "$metadata/Info.plist"
    plutil -insert MinimumOSVersion -string 16.0 "$metadata/Info.plist"
    plutil -insert CFBundleSupportedPlatforms -json '["iPhoneOS"]' "$metadata/Info.plist"
fi
cc=(xcrun --sdk "$platform" clang -arch arm64 "${flags[@]}" -fobjc-arc -Wall -Wextra -Werror)
"${cc[@]}" "${image_flags[@]}" -Wl,-dead_strip -Wl,-S -Wl,-exported_symbols_list,renderer.exports \
    -framework Foundation -framework IOSurface \
    -framework Security -framework CoreFoundation -lresolv -liconv \
    MPVRRenderProvider.m mpvr_surface.c "$CARGO_TARGET_DIR/$target/$profile/libmapple_pvr_runtime.a" \
    -o "$binaries/MapplePVRRenderer"
"${cc[@]}" -framework Foundation -framework IOSurface surface-check.m -o "$output/surface-check"
cp "$CARGO_TARGET_DIR/$target/$profile/mapple-pvr-runtime" "$output/mapple-pvr-runtime"
if [[ "$profile" == release ]]; then
    xcrun strip -x "$binaries/MapplePVRRenderer" "$output/mapple-pvr-runtime" "$output/surface-check"
fi
if [[ -n ${METAL_DEVELOPER_DIR:-} ]]; then
    # Compile the optional, authored fixture with an Xcode installation containing Metal.
    (export DEVELOPER_DIR="$METAL_DEVELOPER_DIR"
     xcrun --sdk "$platform" metal -fmodules-cache-path="$CARGO_TARGET_DIR/metal-cache" \
         -std="$shader_standard" -c word-check.metal -o "$CARGO_TARGET_DIR/word-check-$platform.air"
     xcrun --sdk "$platform" metallib "$CARGO_TARGET_DIR/word-check-$platform.air" \
         -o "$output/word-check.metallib")
fi
