# mapple android-compat: environment for the host probes (hwvk_probe, hwvk_probe_km, icd_probe_km, gl_probe, eh_probe).
# Source it after `make`: `. mapple/gpu/android-compat/tools/probe-env.sh`. The Android root is
# stock/devonn-vendor/gpu-root (vendor GPU closure + Android 13 libc++.so; tools/fetch-vendor-gpu.sh re-makes it) with
# build/stubs copied into its system/lib64.
_ac="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/.." && pwd)"
_root="$(cd "$_ac/../../../stock/devonn-vendor/gpu-root" && pwd)"
cp -n "$_ac"/build/stubs/*.so "$_root/system/lib64/" 2>/dev/null
export ACOMPAT_ROOT="$_root" HYBRIS_LINKER_DIR="$_ac/build" HYBRIS_BUILD_PROP="$_root/vendor/build.prop"
export HYBRIS_LD_LIBRARY_PATH="$_root/system/lib64:$_root/vendor/lib64/hw/mt6855:$_root/vendor/lib64/egl/mt6855:$_root/vendor/lib64/mt6855:$_root/vendor/lib64"
export HYBRIS_DONT_PRINT_SYMBOLS_WITHOUT_HOOK=1
unset _ac _root
# e.g.  ACOMPAT_DEVICE=km build/icd_probe_km build/libvulkan_pvr.dylib
