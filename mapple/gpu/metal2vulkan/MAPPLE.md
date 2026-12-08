# metal2vulkan for PowerVR (Vulkan 1.1): the mapple fork

Upstream: https://github.com/steelbrain/metal2vulkan, `master` at `0c9db49` (24 Nov 2026). The fork branch is
`mapple/pvr-vk11`; every change is marked `mapple:`. Licence as upstream: GPL-2.0-or-later OR LGPL-3.0-or-later.

## Why a fork

The devonn GPU (Imagination BXM-8-256) runs only Imagination's closed Android driver, loaded through
`mapple/gpu/android-compat`. That driver reports Vulkan **1.1.170**. Upstream's floor
(`crates/metal2vulkan-runtime/src/floor.rs`) requires all of the following, which this driver does not provide:
- Vulkan 1.3;
- `VK_EXT_robustness2`;
- `VK_EXT_calibrated_timestamps`;
- `dynamicRendering`, `maintenance4`, `subgroupSizeControl` and `computeFullSubgroups`;
- demote, terminate and zero-initialized workgroup memory;
- extended dynamic state 1 and 2, used as core 1.3 in `render_encoder.rs`;
- SPIR-V 1.5.

The driver does list most of the 1.2/1.3 features as extensions:
- synchronization2, timeline semaphores, buffer device address, descriptor indexing, the memory model, scalar
  block layout, host query reset;
- spirv_1_4, create_renderpass2, imageless framebuffer, depth/stencil resolve, image robustness, line
  rasterization, custom border colour, push descriptors.

## Option (a) vs (b): estimates

**(a) A separate Vulkan layer ("vk13-on-11") between upstream metal2vulkan and the driver: 6.5–8.5 weeks.** It
must present a full Vulkan 1.3 device:
- core-1.3 aliases for every promoted command: 0.5 wk;
- dynamic rendering → render pass + imageless framebuffer, including pipelines created with
  `VkPipelineRenderingCreateInfo`: 1–1.5 wk;
- extended dynamic state 1+2 → pipeline variants. The layer must deep-copy every `VkGraphicsPipelineCreateInfo`
  with its pNext chains and recompile at draw time. This is the largest part, 2 wk;
- nullDescriptor → substitute descriptors in `vkUpdateDescriptorSets`, update templates and push descriptors: 1 wk;
- SPIR-V 1.5 → 1.4 down-conversion plus demote/terminate/zero-init rewrites, done blind on any module: 1.5 wk;
- calibrated timestamps, maintenance4 queries, subgroup-size reporting: 0.5 wk.

It is generic, but it re-implements by guesswork what the runtime already knows: which state a Metal encoder
sets, its attachments, its descriptor slots.

**(b) Patching the runtime and translator: 4.5–6 weeks**, plus rebases on upstream (active: commits daily). It
works inside the code that already has the knowledge:
- floor and query through extensions: done, see P1;
- render passes in `pass.rs`/`render_encoder.rs`, where each encoder is already "one dynamic rendering" with
  known attachments, load and store actions: 1–1.5 wk;
- pipeline variants keyed on the Metal state the encoder sets (cull mode, winding, depth-stencil state,
  primitive class), in `pipeline.rs`'s cache: 1–1.5 wk;
- null descriptors from the runtime's own slot table: 0.5–1 wk;
- the translator's own profile flags. It already has `demote_to_helper`, `terminate_invocation`,
  `zero_initialize_workgroup_memory` and `null_descriptor` switches; the remaining work is a SPIR-V 1.4 target:
  1 wk;
- timestamps on the host clock, KHR command names, subgroup size: 0.5 wk.

**Chosen: (b)**, the smaller of the two. Its cost is the rebase. Keeping every patch behind
`METAL2VULKAN_FLOOR=vk11` (upstream behaviour unchanged otherwise) and in few files keeps that cost small.

## Patch series

Host testing: `METAL2VULKAN_FLOOR=vk11-force` reads any device as the PowerVR driver: Vulkan 1.1.170, its device
extension list (`pvr_floor::PVR_DEVICE_EXTENSIONS`), and features through the extension structures. With
`METAL2VULKAN_FLOOR_ALLOW_PENDING=1`, the host device's own shortfalls are reported and ignored, as are any
fallbacks not yet implemented. On Mesa lavapipe (Homebrew `mesa`, `VK_ICD_FILENAMES=.../lvp_icd.aarch64.json`,
`RUSTFLAGS="--cfg m2v_cpu_icd"`), the runtime's device tests run through every fallback below. MoltenVK 1.4.2 is
below even the upstream floor (descriptor limits, `nullDescriptor`, `logicOp`), so it is not usable for this.

| # | patch | files | status |
|---|---|---|---|
| P1 | Lower floor: a 1.1 device is read through its extensions' structures; missing items become named `Capabilities::fallbacks` | `pvr_floor.rs` (new), `floor.rs`, `lib.rs`, `tests/floor.rs` | done; unit tests |
| P2 | Device creation on 1.1: the extensions' feature structures are chained instead of `Vulkan1{1,2,3}Features`; core 1.2/1.3 commands load through their KHR/EXT names (`pvr_floor::load_device`); 1.1/1.2/1.3 properties come from 1.1 structures and extensions | `pvr_floor.rs`, `device.rs`, `floor.rs` | done; compute device test passes forced on lavapipe with no validation messages |
| P3 | Render passes: a single-subpass `VkRenderPass2` per attachment set / load-store / layout, with a by-region self-dependency; framebuffers cached by view and destroyed by the reaper with their views; pipelines get a compatible pass | `pvr_passes.rs` (new), `pass.rs`, `render_encoder.rs`, `render.rs`, `device.rs`, `reaper.rs` | done; draw, depth-stencil, interpolation and alpha tests (41) pass forced on lavapipe |
| P4 | Pipeline variants: cull, winding, topology, restart, depth/stencil tests and ops, depth-bias enable and viewport count are baked (`render::Baked`) and keyed in the content's `later` list; Vulkan 1.0 dynamic states only | `render.rs`, `render_encoder.rs`, `floor.rs` | done; a statically discarding variant records no state |
| P5 | Null descriptors: null elements are left out of `vkUpdateDescriptorSets` (`pvr_floor::update_descriptor_sets`). The arrays are partially bound / update-unused-while-pending, so stale or never-written elements are valid while unused; an unbound slot reads undefined values, not zeros | `pvr_floor.rs`, `arrays.rs`, `device.rs` | done |
| P6 | Translator: SPIR-V 1.4 output, demote/terminate/zero-init off through the profile | `crates/metal2vulkan/` | done: `DeviceDescription::spirv_version = V1_4` (set by the runtime when `fallbacks.spirv_1_4`); zero-init by stores implemented; P6b paused (see below) |
| P7 | Host-clock timestamps: calibration anchored to completions (`times.rs`); subgroup size and maintenance4 still to check on the device | `times.rs`, `device.rs` | timestamps done |
| P8 | (from M4-WSI-PLUGIN.md) drop the `KHR_swapchain` requirement on the lower floor: presentation goes through IOSurface-backed textures | `floor.rs` | planned |
| P9 | (from M4-WSI-PLUGIN.md) SYNC_FD export of the submission's semaphore for IOSurface fences | `submit.rs` | planned |

Forced lavapipe run of all 525 runtime device tests (P1–P7): **496 pass, 29 fail, no validation messages**.
- 9 failures assert counts of pipelines made, which variants change on purpose: they are made at first draw.
- 3 are timestamp ordering checks; the anchoring is approximate.
- 3 expect zeros from nil slots (P5 semantics).
- 1 is layered rendering, refused by design.
- 8 are pipeline-cache blob tests (host-test artifact, to check).
- 2 are quad/subgroup-size kernels (subgroup fallback still pending).
- 1 is a border colour through a swizzled view (no `border_color_swizzle` on PowerVR).
- 2 are textures over buffers in place.

Building: `rust-toolchain.toml` pins `nightly-2026-11-03`. It is installed under `~/open-mapple/.toolchains/rust`
(rustup, cargo and the target dir; git-ignored, outside `/private/tmp`, which macOS purges). Set up with `. ./env.sh`
(toolchain only) or `. ./env.sh gpu` (adds lavapipe, the validation layer and `--cfg m2v_cpu_icd`).
`./run-forced.sh '<regex>'` runs matching device tests on lavapipe read as the PowerVR with the real capability dump.
Host packages: Homebrew `mesa` (lavapipe), `vulkan-validationlayers`, `molten-vk` (not used: below the upstream floor).

## P6b state (paused 29 Nov 2026: GPU work on hold until native cellular is done)

**Done, in the working tree, not committed; the fork compiles.**
- `crates/metal2vulkan/src/ash_interop/query.rs`: `DeviceDescription::query` reads `METAL2VULKAN_FLOOR` and calls `query_under(.., LowerFloor)`.
- Under `vk11` / `vk11-force`, an effective-1.1 device that lists `VK_KHR_spirv_1_4` is read through its promoted structures. These are folded into `v11`/`v12` (`Promoted`, `fold_promoted_features`, `fold_promoted_properties`), mirroring `pvr_floor::query_promoted` / `promoted_properties`.
- The resulting description carries api 1.2 and `spirv_version = V1_4`; formats are queried at the real 1.1.
- `vk11-force` masks the version to 1.1.170 and filters extensions to a copy of `PVR_DEVICE_EXTENSIONS`. Keep that copy equal to the runtime's list.
- Unset variable: upstream behaviour.
- Tests in `ash_interop/tests.rs` use the fake device: chains, fold, refusals, the forced mask, and that the description derives a 1.4 `Device`. They pass, as do `device::` and `spirv::serialize`.

**Next steps**
1. Runtime: in `floor::shader_extension`, map `VK_EXT_image_robustness` → `VkExtension::ExtImageRobustness` and `VK_KHR_synchronization2` → `KhrSynchronization2`, plus every other 1.3-promoted extension whose feature the floor enables. At api 1.2 `with_enabled` needs them.
   The forced lavapipe run currently fails there, after the query succeeds: "enables RobustImageAccess without exposing it".
2. Re-run on lavapipe, from `gpu-env.sh`:
   `METAL2VULKAN_FLOOR=vk11-force METAL2VULKAN_FLOOR_ALLOW_PENDING=1 cargo test -q -p metal2vulkan-runtime --lib tests::draw::on_device::every_device_draws_triangles_where_metal_puts_them -- --exact`
   Then run the full forced device suite.
3. Open issues:
   - `ShaderViewportIndexLayerEXT` needs `VK_EXT_shader_viewport_index_layer`, which PowerVR does not list, so layer/viewport outputs are refused.
   - `metal2vulkan-devtools` `spirv_val`/`check_l3` share one temp-file prefix, which causes rare parallel-test flakes.
   - `api_signatures.tsv` and the refusal document still need the runtime's new items blessed.

## State at the pause (29 Nov, GPU work stopped for native cellular)

**Build state.** The fork compiles: `cargo check -p metal2vulkan-runtime`, `cargo check -p metal2vulkan`, and the device-test
build with `RUSTFLAGS="--cfg m2v_cpu_icd"`. `cargo test -p metal2vulkan-runtime --lib floor` gives 39 passing (run it
without RUSTFLAGS). Nothing is committed; branch `mapple/pvr-vk11`, upstream `0c9db49`.

**Environment.** Toolchain: `. scratchpad/rust/env.sh`. Device tests on lavapipe: `. scratchpad/rust/gpu-env.sh`.
`scratchpad/rust/run-forced.sh '<test regex>'` runs each matching device test in its own process under
`METAL2VULKAN_FLOOR=vk11-force` and `METAL2VULKAN_FLOOR_ALLOW_PENDING=1`.

**Done since the table above was written:**
- Statically discarding P4 variants record no state.
- P6 is wired in: `fallbacks.spirv_1_4` is set below 1.2, which sets `description.spirv_version = V1_4`.
- Fixed-subgroup fallback: without subgroupSizeControl, no stage gets `VkPipelineShaderStageRequiredSubgroupSizeCreateInfo` or
  subgroup flags (`stage.rs`, `render.rs`).
- P6b, the translator's query of a 1.1 device, is done on the translator side (see "P6b state" above).

**Last full forced run.** 496 of 525 pass, with no validation messages. That run was before the subgroup and P6b
changes; the 29 failures are classified in the list above.

**Next steps, in order:**
1. Runtime: in `floor::shader_extension`, map `VK_EXT_image_robustness` → `VkExtension::ExtImageRobustness`,
   `VK_KHR_synchronization2` → `KhrSynchronization2`, and every other promoted extension whose feature the lower floor
   enables. Without this, the translator's `with_enabled` refuses on a 1.1 device ("enables RobustImageAccess without
   exposing it"). Then re-run `run-forced.sh 'tests::'`.
2. Read `mapple/gpu/android-compat/pvr-device-caps.txt` when the km helper writes it. Check `shaderInt64` and
   `bufferDeviceAddress` first. If either is missing, design the fallback: int64 emulation in the translator, and buffer
   access without device addresses. Then check the descriptor limits (TEXTURES = 65 536 update-after-bind), subgroup
   size and texel alignments against the floor's `limits()`.
3. Remaining failures:
   - timestamp ordering: calibrate with a real timestamp query on the queue instead of anchoring to completions;
   - border colour through a swizzled view: PowerVR has no `border_color_swizzle`, so refuse or pre-swizzle;
   - the pipeline-cache blob tests (8) and texture-over-buffer tests (2), not yet diagnosed;
   - the pipeline-count assertions (9), which P4 changes on purpose: make those tests variant-aware.
4. M4a, the ICD shim `libvulkan_pvr.dylib` (M4-WSI-PLUGIN.md §1), against the km's render node.

## Resumed, 30 Nov

**The translator path works on 1.1 devices.** `floor::shader_extension` maps the promoted extensions
(`VK_EXT_image_robustness`, `VK_KHR_synchronization2`, push descriptors, viewport-index-layer, 4444 formats,
provoking vertex). `creation_extensions()` includes them under the lower floor only, so upstream's set is unchanged.

**The real PowerVR capabilities drive the host profile.** Set `METAL2VULKAN_FLOOR_CAPS=<pvr-device-caps.txt>` together
with `vk11-force`, and the host device is read with the dump's extensions, features (per member, plus extension-presence
features) and limits. `pvr_floor::Caps`; `run-forced.sh` sets it by default.

**The stock driver against the lower floor.** The app-owned renderer in `../powervr/runtime` can query the stock driver directly with `mapple-pvr-runtime --check DRIVER`. Its `PhysicalDevice::check` uses the reported workgroup dimensions, the selected queue's timestamp width and the actual memory types. A connect-only host enumeration of the stock BXM-8-256 passes this check with `METAL2VULKAN_FLOOR=vk11`. It opens no logical device. The captured-data regression `tests::floor::the_powervr_dump_against_the_lower_floor` asserts these same properties.

New fallbacks from the dump:

| item the PowerVR lacks | fallback |
|---|---|
| `VK_KHR_swapchain` | P8: the surface instance extension is optional under the lower floor (`instance.rs`); presentation goes through IOSurface |
| `samplerAnisotropy` | the translator filters anisotropically in the shader (its profile has the feature off) |
| `shaderImageGatherExtended` | gathers with non-constant offsets are refused per shader |
| `bresenhamLines` | lines by the device's rule (`render.rs`) |
| `multiViewport` (`maxViewports` 1) | `set_viewports` takes one viewport |
| `dualSrcBlend` | dual-source fragment outputs are refused per shader |
| 512 threads per workgroup, X/Y dimensions up to 512 | The translator bounds total threads by the reported limit. A valid group with at most 512 threads cannot exceed 512 on either axis. |
| No queue timestamps | Command buffers complete normally. GPU start/end times are unavailable (zero), and the runtime creates no timestamp queries. |
| Host-visible/coherent memory and host-visible/cached memory are separate types | Shared buffers use a coherent type, preferring cached memory where the same type offers both. CPU reads can be slower on uncached memory. |
| No `VK_KHR_maintenance4` | Heap sizing creates an unbound buffer or image, queries its requirements and destroys it. Image queries preserve the dedicated-allocation requirement. |

These are handled through the translator's profile:
- `shaderDemoteToHelperInvocation`: `OpKill`.
- `shaderBufferInt64Atomics`/`shaderSharedInt64Atomics`: kernels with 64-bit atomics are refused. This is the next
  design item: emulation needs a lock or a CAS on a 64-bit word, which the device cannot do.

`shaderInt64` and `bufferDeviceAddress` are present, so no fallback is needed for them.

**Forced lavapipe run with the real caps: 488 of 525 pass.** The 8 failures beyond the earlier 29:
- dual-source blending: refused by design;
- 3 present tests: no swapchain by design, though the headless-swapchain test panics on the unloaded entry point
  instead of refusing;
- 3 real-size render tests: the translator refuses a sampler handle class with
  `Unsupported{IdentityDomains}` (`pipeline/link.rs:1101`). Next to investigate: which feature from the dump moves
  them onto that path;
- surface export byte count.

**M4a.** `mapple/gpu/android-compat/icd/libvulkan_pvr.dylib` works against the host km harness: interface v5,
instance 1.1.170, one physical device "PowerVR BXM-8-256", and 67 device extensions with `VK_ANDROID_native_buffer`
hidden. `vkCreateDevice` reaches the km and crashes there in the host harness
(`RGXTDMCreateStaticMem` → `PVRSRVMakeLocalImportHandle` → km), which is beyond connect-only.

**Next steps:**
1. The `IdentityDomains` refusals.
2. A clean refusal instead of the panic on a missing swapchain.
3. A design for 64-bit atomics.
4. Real timestamp calibration.
5. The pipeline-cache, texture-over-buffer and border-swizzle failures.
6. Variant-aware pipeline-count tests.
7. Wiring the ICD into metal2vulkan's `Instance::with_drivers` on the host.

## Durable setup (30 Nov)

Everything this work needs that lived in the session scratchpad now lives in the repo or next to it:
- **Toolchain:** `~/open-mapple/.toolchains/rust` (`.toolchains/.gitignore` ignores it all), used through `env.sh`.
- **Test script:** `run-forced.sh` in this directory.
- **Android root for the android-compat probes:** `stock/devonn-vendor/gpu-root`. It holds the vendor GPU closure
  and Android 13 `libc++.so`; `mapple/gpu/android-compat/tools/probe-env.sh` sets the environment. Two gaps:
  - The scratchpad purge had already taken the EGL/GLES libraries, `libPVRMtkutils.so` (served by the shim anyway)
    and `build.prop`. `mapple/gpu/android-compat/tools/fetch-vendor-gpu.sh` re-extracts the whole set from the
    stock firmware (a ~3 GB download, with `tools/sparse2raw.py`); it was not run.
  - The Vulkan path is complete without them: `icd_probe_km` runs from the durable root.
