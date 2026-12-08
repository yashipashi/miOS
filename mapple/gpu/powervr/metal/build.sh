#!/bin/bash
# Build a process-private Metal frontend; this does not register a system GPU.
set -eo pipefail
if [[ $# != 1 ]]; then
    echo "usage: $0 OUTPUT_DIR" >&2
    exit 2
fi
mkdir -p "$1"
output=$(cd "$1" && pwd)
source_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$source_dir/../../../.." && pwd)
source "$root/mapple/gpu/metal2vulkan/env.sh" ""
# The workspace nightly has only the macOS standard library. The installed
# stable compiler has the iOS target and satisfies the translator's Rust floor.
export RUSTUP_HOME="${PVR_RUSTUP_HOME:-$HOME/.rustup}"
export RUSTUP_TOOLCHAIN="${PVR_RUSTUP_TOOLCHAIN:-stable}"
# A parent runtime-check shell may export its nightly compiler by absolute path.
# Select the compiler and standard library from the same requested iOS toolchain.
export RUSTC="$(rustup which rustc)" RUSTDOC="$(rustup which rustdoc)"
export IPHONEOS_DEPLOYMENT_TARGET=16.0 METAL2VULKAN_FLOOR=vk11
export DEVELOPER_DIR="${PVR_DEVELOPER_DIR:-/Applications/Xcode-15.4.app/Contents/Developer}"
# Cache identity: only the sources that can change what the cache directory holds. The translator
# crates (local patches included) produce the lowerings; the compat layer's ABI can reach into the
# driver's opaque pipeline blobs. The runtime and this bridge are left out on purpose: lowering and
# record names already carry the translator's semantics version and every lowering input, and the
# driver validates its own blob by header and create-info hash, so a runtime or frontend rebuild
# keeps the warm cache instead of starting cold (mapple, 7 Dec 2026).
export NMB_RUNTIME_ID=$(python3 - "$root/mapple/gpu/metal2vulkan/crates/metal2vulkan" "$root/mapple/gpu/metal2vulkan/crates/metal2vulkan-air" "$root/mapple/gpu/android-compat/shim" "$root/mapple/gpu/android-compat/include" <<'PY'
import hashlib
from pathlib import Path
import sys
digest = hashlib.sha256(b"mapple-pvr-metal:vk11:translator-scope\0")
for index, directory in enumerate(sys.argv[1:]):
    root = Path(directory)
    paths = sorted(path for path in root.rglob("*") if path.is_file()
                   and ".git" not in path.parts
                   and (path.suffix in (".rs", ".toml", ".c", ".h", ".def") or path.name == "Cargo.lock"))
    for path in paths:
        digest.update(f"{index}/{path.relative_to(root)}\0".encode())
        digest.update(path.read_bytes())
print(digest.hexdigest())
PY
)
export NMB_COMPONENT_ID=mapple-pvr-metal
export NMB_FIXTURE_AIR="$output/runtime_examples.air"
export NMB_FC_AIR="$output/function_constant.air"
export NMB_YCBCR_AIR="$output/ycbcr.air"
export NMB_SCANOUT_AIR="$output/scanout.air"
fixtures="$root/mapple/gpu/metal2vulkan/crates/metal2vulkan-validation/fixtures/public"
llvm_as=${LLVM_AS:-/opt/homebrew/opt/llvm/bin/llvm-as}
# Keep identical embedded fixtures' mtimes: Objective-C-only edits should not
# rebuild the Rust static library because an assembler rewrote the same bytes.
assemble() {
    "$llvm_as" "$1" -o "$2.tmp"
    if cmp -s "$2.tmp" "$2"; then rm "$2.tmp"; else mv "$2.tmp" "$2"; fi
}
assemble "$fixtures/examples/runtime_examples.ll" "$NMB_FIXTURE_AIR"
assemble "$fixtures/kernel_function_constant_gate_fold.ll" "$NMB_FC_AIR"
assemble "$source_dir/shaders/ycbcr_convert.ll" "$NMB_YCBCR_AIR"
assemble "$source_dir/shaders/scanout_convert.ll" "$NMB_SCANOUT_AIR"
cd "$source_dir"
cargo build --locked --release --target aarch64-apple-ios
# Pipeline persistence requires the matching pointer-free Android mutex/condition
# ABI. Package this binary alongside the frontend instead of inheriting an older
# compatibility library from the owner's dependency IPA.
compat="$output/android-compat"
make -j4 -C "$root/mapple/gpu/android-compat" IOS=1 \
    IOS_SDK="$(xcrun --sdk iphoneos --show-sdk-path)" B="$compat" "$compat/libandroid-compat.dylib"
cp "$compat/libandroid-compat.dylib" "$output/MappleCompat"
install_name_tool -id @rpath/MappleCompat.framework/MappleCompat "$output/MappleCompat"
xcrun strip -x "$output/MappleCompat"
xcrun --sdk iphoneos clang++ -arch arm64 -miphoneos-version-min=16.0 \
    -O2 -std=c++17 -fobjc-arc -fblocks -DNATIVE_GPU_TRACE_OPTIONAL -dynamiclib \
    -install_name @rpath/libMapplePVRMetal.dylib -Wl,-dead_strip \
    -framework Foundation -framework Metal -framework IOSurface -framework IOKit \
    -framework Security -framework CoreFoundation -lresolv -liconv \
    -Wl,-rpath,@loader_path/Frameworks \
    NativeBridgeMetalFrontend.mm MPVRDevice.mm "$CARGO_TARGET_DIR/aarch64-apple-ios/release/libmapple_pvr_metal.a" \
    -o "$output/libMapplePVRMetal.dylib"
xcrun strip -x "$output/libMapplePVRMetal.dylib"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 \
    -fobjc-arc -Wall -Wextra -Werror \
    -framework Foundation -framework Metal -framework IOSurface -framework IOKit \
    -Wl,-rpath,@executable_path/Frameworks \
    "$source_dir/../metal-surface-check.m" -o "$output/metal-surface-check"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 \
    -fobjc-arc -Wall -Wextra -Werror \
    -framework Foundation -framework Metal -framework IOSurface \
    "$source_dir/surface-reuse-check.m" -o "$output/surface-reuse-check"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 \
    -fobjc-arc -Wall -Wextra -Werror \
    -framework Foundation -framework Metal -framework IOSurface \
    "$source_dir/clear-upload-check.m" -o "$output/clear-upload-check"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 \
    -O2 -fobjc-arc -Wall -Wextra -Werror -framework Foundation -framework Metal \
    "$source_dir/framebuffer-fetch-check.m" -o "$output/framebuffer-fetch-check"
xcrun --sdk iphoneos metal -std=ios-metal2.4 -c "$source_dir/framebuffer-fetch.metal" -o "$output/framebuffer-fetch.air"
xcrun --sdk iphoneos metallib "$output/framebuffer-fetch.air" -o "$output/framebuffer-fetch.metallib"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 \
    -Wall -Wextra -Werror "$source_dir/phone-check.c" -o "$output/run-metal-check"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 \
    -Wall -Wextra -Werror "$source_dir/trial.c" -o "$output/metal-trial"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 \
    -fobjc-arc -Wall -Wextra -Werror \
    -framework Foundation -framework Metal -framework IOSurface -framework IOKit \
    -framework QuartzCore -framework CoreGraphics -Wl,-rpath,@executable_path/Frameworks \
    "$source_dir/coreanimation-check.m" -o "$output/pvr-coreanimation-check"
xcrun --sdk iphoneos metal -fmodules-cache-path="$output/metal-cache" \
    -std=ios-metal2.4 -c "$source_dir/check.metal" -o "$output/check.air"
xcrun --sdk iphoneos metallib "$output/check.air" -o "$output/check.metallib"
codesign -f -s - "$output/libMapplePVRMetal.dylib" "$output/MappleCompat" "$output/metal-surface-check" "$output/surface-reuse-check" "$output/clear-upload-check" "$output/framebuffer-fetch-check" "$output/run-metal-check" "$output/pvr-coreanimation-check" "$output/metal-trial"
