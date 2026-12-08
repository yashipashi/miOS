# mapple: environment for building and testing this fork. Source it: `. mapple/gpu/metal2vulkan/env.sh [gpu]`
#   (no argument)  the pinned nightly from ~/open-mapple/.toolchains/rust (durable; /private/tmp is purged by macOS)
#   gpu            also Mesa lavapipe (Homebrew `mesa`), the Khronos validation layer (Homebrew
#                  `vulkan-validationlayers`) and the device-test cfg, for the runtime's device tests
_root="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/../../.." && pwd)"
export RUSTUP_HOME="$_root/.toolchains/rust/rustup" CARGO_HOME="$_root/.toolchains/rust/cargo"
export CARGO_TARGET_DIR="$_root/.toolchains/rust/target"
# the toolchain file asks for components the offline install lacks; name the toolchain itself
export RUSTUP_TOOLCHAIN=nightly-2026-11-03-aarch64-apple-darwin
export PATH="$CARGO_HOME/bin:$PATH"
unset RUSTFLAGS
if [ "$1" = gpu ]; then
	export VK_LAYER_PATH=/opt/homebrew/share/vulkan/explicit_layer.d
	export VK_ICD_FILENAMES=/opt/homebrew/share/vulkan/icd.d/lvp_icd.aarch64.json
	export DYLD_FALLBACK_LIBRARY_PATH=/opt/homebrew/lib
	export RUSTFLAGS="--cfg m2v_cpu_icd"
fi
unset _root
