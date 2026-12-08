# PowerVR Metal frontend

The 5 December system deployment was rolled back after the owner reported a severe UI slowdown. Logs also captured a backboardd 2D-engine lockup, a GPU page-catalog fault and `ERROR_DEVICE_LOST`. On 6 December, stackshots identified coarse GPUEB mailbox polling while the driver held its power lock. Bounded short polling reduced a controlled 1,200-frame textured CoreAnimation workload from 59.2 ms to 12.7 ms at the 95th percentile (19.9 to 85.7 frames/s); all 2,592,000 final pixels matched. This is an offscreen workload, not a measurement of interactive UI frame rate. [Power-transition evidence](../../../../evidence/devonn-gpu-power-poll-20261206.log) · [Earlier regression and rollback](../../../../evidence/devonn-system-metal-regression-20261205.log).

The diagnostic kernel is installed without automatic Metal publication. The current boot uses `mp_4k=1` for the corrected guest page model and a normal firmware OPP request of 950 MHz, with the factory 3 ms idle timeout. These are experimental handset settings, not a fully qualified default. Bounded system trials have restored software rendering, with automatic restoration of software rendering on a frontend failure or repeated excessive command latency. Recent compositor commands initially took 15–22 ms, but lock-screen transitions still produced 377–677 ms completion outliers. The bounded trials restored software rendering without establishing sustained interactive qualification. A hands-on `--watch` trial keeps the recovery guard running while waiting for actual interaction. The exact final kernel/frontend also repeated the offscreen workload at 87.33 frames/s with a 12,422 microsecond p95, all final pixels correct, and no frontend failure/refusal. Neither the earlier device-loss fault nor interactive responsiveness has yet been established as resolved. The original cellular rollback image remains available.

The devonn frontend implements Objective-C Metal objects over metal2vulkan and the phone's physical PowerVR BXM-8-256. `MPVRDevice` registers through Metal.framework's `IOAcceleratorES` plugin discovery. The handset's backboardd compositor has submitted and completed GPU render passes and draws through this device, with no frontend failures in the observed run. This remains an experimental driver. [Filtered handset checks](../../../../evidence/devonn-system-metal-20261205.log).

The independent consumer verifies the device's registry entry leads through `IOAcceleratorES` and `PVRKM` to the hardware-read BVNC 35.3.408.101. It uses public Metal APIs and checks:

| Work | Handset result |
| --- | --- |
| Compute | Two different 257-word inputs, every output checked |
| Writable and read-only no-copy buffers | Two CPU updates per allocation, both GPU results and the final deallocator checked |
| RGBA8 and BGRA8 mipmaps | All 85 texels across four levels of each format checked |
| Clear and patterned triangle | All 2,048 pixels checked |
| IOSurface render | CPU-visible GPU writes, including a 61×31 texture with 320-byte rows and preserved padding |
| BGRA storage texture | All 2,048 authored shader writes checked |
| CoreImage and CARenderer | The phone's own renderers; stripe and alpha-blend results checked across all 2,048 pixels |
| Native surface synchronization | An unsubmitted promise and a submission held by an imported native semaphore block CPU access; IOSurfaceLock waits for hardware completion without vkWaitForFences |
| Resource IDs and surface aliases | Distinct texture and sampler IDs, raw IDs sampled through a Tier 2 argument buffer, GPU writes through a peer texture, and subsequent CPU updates; all 2,048 pixels checked on the handset and native Apple M2 |

The authored compute, no-copy, mipmap and triangle consumer also passes on the host's native Apple M2 Metal device. This is separate from tests of the translator: the isolated development worktree holds the focused changes and their validation history, while the consumer builds the existing Vulkan 1.1 port in this working copy.

The isolated development gates passed 3,633 published-crate/tool tests, 1,315 validation tests,
1,043 conformance tests, Clippy, Rustdoc and doctests. The bridge's 30 host tests and the kernel's
address/undefined sanitizer harness and native checkpoint replay passed. A release-mode probe of
all 79 available public authored cases in the runtime-sampler/argument-buffer texture family had
69 compiled results and 10 typed refusals, no failed cells; its cold slowest compile was 88 ms
and peak worker RSS 31,637,504 bytes. The warm pass cached all 79 cells and read no source shard.
Another 340 cases refer to private source shards absent from this checkout and the read-only
reference; those cases were not qualified. This is not a full private-corpus audit.

## Memory and scheduling

IOSurfaces are imported through retained native dma-buf descriptors. Ordinary no-copy buffers use page-aligned VM aliases, then a native descriptor that wires the calling task's pages. Read-only pages are prepared without requiring CPU write access; PMR and GPU mapping permissions cannot upgrade them to writable. The fd retains the descriptor independently of the connection that exported it. No pixel or buffer copy implements these imports.

CPU cache ownership for ordinary imported pages crosses explicit kernel ioctls before submission and after GPU completion. Repeated inputs exposed stale bytes when the frontend relied only on user-space cache maintenance. The kernel now performs cache operations over its retained mapping. IOSurfaces use their native cache-maintenance and producer-fence contract. A command publishes its surface promise before commit returns, captures submitted hardware fences before scheduled handlers run, and retains resources through actual completion.

`../dmabuf-surface-check.c` holds a real submission with an imported sync-fd semaphore, releases its native timeline after 250 ms, and checks both pending exclusion and CPU-lock completion. The initial Vulkan event gate was unreliable on this OEM driver: some jobs completed while the event still reported reset. The final regression uses the native dependency and passed in three fresh processes on the compositor boot. Its bounded release fits IOSurface's one-second CPU wait budget.

The runtime reads legacy format feature bits on Vulkan 1.1 drivers that do not expose `VkFormatProperties3`. BGRA storage writes use a compatible RGBA storage view with channel conversion where the queried format support requires it. Isotropic runtime sampling works without Vulkan samplerAnisotropy; an anisotropic sampler descriptor remains an explicit refusal on this device.

The frontend does not advertise Apple3: that family requires extended-range pixel formats, whose blending contract the translator has not implemented. Capability answers apply equally to all callers. See Apple's [Metal feature tables](https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf).

The Android compatibility layer keeps Darwin mutexes and condition variables outside Android objects. The previous pointer-in-object translation polluted serialized pipeline caches: a fresh process crashed through `vulkan.mtk.so+0x602b8` while locking the producer's heap address. Authored save/reload tests now render and clean up correctly. Runtime persistence uses the existing bounded cache, with a 32 MiB translation cap; its namespace includes compatibility sources and the kernel's Android/DDK page model. The build and packager supply the matching `MappleCompat` binary together with the frontend.

An optional `mp_4k=1` kernel configuration gives Android/DDK clients 4 KiB logical pages while native VM and backing allocations remain 16 KiB. This addresses an observed image cleanup mismatch: a one-page reservation received a three-page unmap from the OEM driver's hard-coded 4 KiB destruction path, which returned out-of-range before reaching the kernel. The matching compatibility library reads `kern.mapple_pvr_guest_page_shift` for `getpagesize`, page-related `sysconf` queries and `getauxval(AT_PAGESZ)`. New CPU mapping requests state their handle page unit explicitly; small PMRs map through their authenticated, zero-padded native backing. Host sanitizer checks cover 4/8/12/20 KiB mappings, boundary writes, over-length refusal and invalid handle units. The initial handset shader and fresh-process cache reload both pass all 2,048 pixels and release all extended reservations without the earlier descriptor/heap warnings. Full compositor qualification is still pending.

## Source and build

The frontend and Rust C ABI are vendored from [UniXNU/AdrenoMetal revision 7f93d4a52606cd210cb4a11946e26746e2f684ca](https://github.com/UniXNU/AdrenoMetal/tree/7f93d4a52606cd210cb4a11946e26746e2f684ca), at the compatible metal2vulkan base. See `UPSTREAM`, `LICENSE`, file notices and `bridge/licenses`. The original Adreno kernel and plugin are not included. Local changes implement PowerVR discovery, memory import, synchronization and capability handling.

The build requires the Rust iOS standard library, Xcode 15.4 and Homebrew LLVM. It uses stable Rust from `~/.rustup`; `PVR_RUSTUP_HOME`, `PVR_RUSTUP_TOOLCHAIN`, `PVR_DEVELOPER_DIR` and `LLVM_AS` can override tools. Build outputs stay in the supplied directory and this working copy's Rust target directory.

```sh
bash mapple/gpu/powervr/metal/build.sh out/pvr-metal-build
python3 mapple/gpu/powervr/metal/package-check.py \
  out/native-data/native-ready-bearer/GPUCheck.ipa \
  out/pvr-metal-build out/pvr-metal-check \
  --vulkan /path/to/MappleVulkan-shared \
  --android-linker /path/to/matching/q.so \
  --gralloc-extra /path/to/libgralloc_extra.so \
  --mtk-utils /path/to/libPVRMtkutils.so
```

Packaging requires a new output directory, the owner's existing GPU Check IPA, the shared-memory ICD, the matching Android linker with native-page JIT support, and authentic allocator helpers from the matching ROM. The helpers go in `NativeGralloc`, ahead of the older compatibility stubs in the loader search path. It copies the verified owner-local Android libraries and graphics frameworks, replaces the ICD, adds the frontend and independent authored checks, and records SHA-256 digests. Proprietary OEM inputs remain local. Add `--system-bundle` and use a `.bundle` output path to stage the `MapplePVRMetal` executable with `Info.plist` and its dependencies for Metal discovery.

Stage the private check directory intact, preserving executable permissions. `run-metal-check --system` runs public system discovery and the IOSurface check as UID/GID 501. `--texture`, `--surface`, `--padded` and `--storage` load the private frontend explicitly for isolated work; keep system discovery disabled when using that route. `--animation-effects` adds full-screen rounded masks and rasterization, checking 2,162,944 interior pixels while excluding antialias edges. These checks do not qualify an installed application's full sandbox.

`run-metal-check --surface-reuse` checks independently created textures over the same IOSurface, publication of CPU updates, and texture/sampler resource IDs. On Tier 2 devices it writes the returned IDs directly into an argument buffer and executes the authored sampling kernel. The IDs come from the runtime's descriptor indices; retrieving a texture ID pins that allocation and index for the texture's lifetime. This is a correctness check, not a UI performance qualification.

`run-metal-check --framebuffer-fetch` executes 64 full-screen implicit color reads per frame,
then mixed reads/writes, signed integer reads and 145 retained render targets. Every pixel is
checked. On the frontend it also requires zero feedback-copy bytes, at most 128 cached
framebuffers, at most eight reusable idle descriptor pools after completion, and zero pass
objects after releasing the stress targets. Driver destruction runs on the reaper thread;
pool reset runs when the next recording acquires a retired pool. Implicit framebuffer inputs use native input attachments in one subpass;
ordinary sampled-texture feedback still follows the Vulkan feedback capability and its counted
copy fallback. Owned workload timing does not establish UI frame rate. The native-input compositor
candidate is being qualified under the recovery guard; live state belongs in the working-directory
progress report rather than this source guide.

Native sync-file merges retain pending producer dependencies and discard completed history. An
imported merged fence uses one checkpoint owned by the importing context; it becomes signalled
only after all source fences really complete, and errors propagate from their producers. This
keeps valid merges within the DDK's fixed checkpoint-list limit. The authored GPU regression in
`../test-gpu-fence-merge.c` holds real GPU producers behind a software gate, imports their merged
fence into another Vulkan device, and checks that its buffer fill stays blocked until release.
The host callback replay (`make -C kernel/mediatek/common/gpu/pvr/host test-checkpoints`) also
checks descriptor closure, context ownership, errors, empty merges and bounded historical state.

The native kernel exposes `MAPPLE_PVR_SHARED_CAPS`, retained IOSurface and user-page fds, user-page cache synchronization and surface producer fences. `mp_gpueb=3 mp_pvrkm=1` enables the tested hardware driver. `mp_pvrmetal=1` initializes firmware and publishes the Metal accelerator before launchd starts graphics clients. Without that argument, `pvr-metal-publish` can publish it for a controlled trial on the current boot. `metal-trial PID` temporarily enables an inactive bundle, verifies and restarts the mobile compositor, and monitors failures and recent command latency for 120 seconds. On failure or if interactive qualification is not established, it parks the plugin executable as well as renaming the bundle, then restarts the compositor. Renaming a bundle alone is insufficient because discovery can still resolve its cached location. A subsequent trial restores the parked executable before enabling it. Software fallback must be confirmed on the restarted process. `metal-trial PID --watch` keeps the same failure and latency checks running while waiting for hands-on interaction; idle time alone does not end that trial. Timing qualification resets if a new compositor PID appears. Status and bounded timing snapshots are kept in `/private/var/tmp/mapple-pvr-metal-501/`. Command-buffer age includes caller idle, and command latency is not display frame rate.

Keep the working cellular arguments when packaging a GPU boot image. The payload permits at most 607 command-line bytes; the builder rejects longer input. The system-Metal image removes only `-enable_kprintf_spam` from the baseline diagnostics to fit `mp_pvrmetal=1`. The separate `~/open-mapple` checkout is a read-only reference, not a build or staging root.

The current boot and deployment inventories are recorded in the working-directory progress
report and its evidence files. Keep system discovery disabled until an owned pixel test and a
comparative interactive trial qualify the candidate. A system trial retains the recovery guard
for device loss, failed commands and degraded latency.
