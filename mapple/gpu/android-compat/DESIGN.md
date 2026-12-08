# android-compat: running the PowerVR Android userland inside iOS processes

Goal: load Imagination's closed Vulkan driver from the devonn vendor partition (`vulkan.mtk.so` + `libsrv_um` +
`libusc` + `libufwriter`, Android arm64 bionic ELF) into a Darwin (iOS 16.7 on our XNU) process, drive it against an
XNU port of the DDK 1.15 kernel driver, and put metal2vulkan on top. The inventory, including both go/no-go checks,
is in [INVENTORY.md](INVENTORY.md).

## 1. Architecture

```
 Metal client (backboardd, apps)
   └─ MapplePVRMetal.bundle (IOAcceleratorES MetalPluginName, like MappleGPU)
        └─ metal2vulkan runtime ── Vulkan 1.3 floor ──► [vk13-on-11 layer, §4]  (M6)
             └─ hwvulkan HAL: vulkan.mtk.so  (HMI → open("vk0") → EnumerateInstanceExtensionProperties /
                                              CreateInstance / GetInstanceProcAddr)
                  ├─ libsrv_um, libusc, libufwriter, libc++ (bionic ELF images)
                  │     loaded by libhybris's bionic linker (q), patched for Darwin: 16 KiB pages, TPIDR rewrite
                  └─ every bionic/Android import ──► hook tables
                        1. Darwin table   shim/  (ABI-translating bionic libc + Android library stand-ins)
                        2. libhybris      hooks.c (pthread objects, properties, misc libc), ported to libSystem
 ─────────────────────── device bridge (bridge/devices.c) ──────────────────────────────────────────
   /dev/dri/renderD128: DRM_IOCTL_VERSION, SET_VERSION, PVR_SRVKM_CMD (bridge calls), mmap(PMR)
   /dev/pvr_sync, sync_file and dma-buf fds
 ─────────────────────── XNU ────────────────────────────────────────────────────────────────────────
   pvrsrvkm (DDK 1.15 services server, ported) behind a cdevsw char device; PVRGPU.cpp power/clock; META firmware
```

## 2. The layer: built on libhybris

libhybris ([github.com/libhybris/libhybris](https://github.com/libhybris/libhybris), commit `7079712`, 2026-06-24) is
imported under `libhybris/`. The hybris code is Apache-2.0 and the bionic linker is BSD. Every local change is marked
`mapple:` in the source. On Linux, libhybris maps bionic onto glibc. Here the glibc-specific parts are ported to
Darwin's libSystem, and the ABI gaps glibc never had (Apple arm64 vs AAPCS64, Darwin struct layouts) get a new shim.

### 2.1 Reused unchanged
- **The bionic linker, libhybris's "q" port** (`hybris/common/q`, ~16k lines: linker.cpp, linker_soinfo,
  linker_namespaces, linker_config, linker_allocator, reloc iterators). It handles:
  - ELF parsing and RELA, JMPREL, RELR and APS2 packed relocations;
  - GNU/SysV hash lookup;
  - symbol versioning (verneed/verdef);
  - namespaces;
  - constructors (DT_INIT, DT_INIT_ARRAY);
  - `dlopen`, `dlsym`, `dladdr` and `dl_iterate_phdr`.
- **Symbol resolution order:** the hook callback first, then libhybris's hook tables, then the ELF images.
- **libhybris hooks.c:**
  - pthread mutex, cond and rwlock translation: a bionic object holds a pointer to a heap host object, with lazy
    init for static initializers, including the recursive and errorcheck initializer values;
  - `pthread_create` and attribute translation;
  - the hook table machinery (`hybris_set_hook_callback`, sorted tables per SDK level);
  - the property cache (`legacy_properties`, reads build.prop);
  - logging, `hooks_shm`.

### 2.2 Ported (glibc → Darwin), all marked `mapple:`
- **Build/compat headers** (`darwin-compat/`):
  - `darwin_compat.h`: `off64_t`, `*64` calls, `basename(const char*)`, `__THROW`, `d_off`→`d_seekoff`, `fpos64_t`,
    COARSE clocks.
  - Linux headers the sources include: `elf.h` from musl (MIT), `sys/prctl.h`, `sys/auxv.h`, `linux/futex.h`,
    `mntent.h`, `malloc.h`, `stdio_ext.h`, `sys/signalfd.h`, `sys/vfs.h`.
  - `glibc_on_darwin.{h,c}` implements ~50 glibc extensions hooks.c calls on Darwin:
    - `pthread_mutex_timedlock`, `pthread_rwlock_timed*`, `pthread_cond_clockwait`, `pthread_getattr_np`, `mremap`;
    - `memrchr`, `wmempcpy`, the `*64` stdio calls, the stdio_ext calls;
    - `timer_*` (ENOSYS);
    - `syscall(SYS_futex)` → `__ulock_wake`.
- **Linker** (`linker_phdr.cpp`, `linker.cpp`, `linker_soinfo.cpp`, `linker_cfi.cpp`, `bionic_futex.h`, `hybris_compat.h`):
  - **16 KiB pages:**
    - `PAGE_SIZE` is 16384.
    - `LoadSegments` reads segments into the reserved range instead of `mmap`ing the file. The vendor libraries
      have 4 KiB p_align, so file offset ≢ address mod 16 KiB.
    - Final protections are set per 16 KiB page after relocation: X if code touches the page, W if non-RELRO
      writable data does (`darwin-compat/mapple_elf_darwin.c`).
  - **TLS:** `mrs Xt, TPIDR_EL0` → `mrs Xt, TPIDRRO_EL0` rewrite at load (INVENTORY §1b explains why this is
    enough). TLSDESC resolvers fail loudly; no vendor library has PT_TLS.
  - **Other fixes:**
    - futex → `__ulock_wait2` / `__ulock_wake`;
    - `realpath_fd` via `F_GETPATH`;
    - CFI shadow without `mremap`;
    - libc.so is an empty stand-in, so there is no `__system_properties_init` to call.
- **hooks.c:** fpos, dirent, cond `__data`, `pthread_setname_np`, `strerror_r` and `freelocale` differences. Bionic
  mutex and cond attributes are unwrapped (they hold a pointer to a Darwin attribute).
- **Properties:** the build.prop path comes from `$HYBRIS_BUILD_PROP`.

### 2.3 New
1. **Darwin bionic shim** (`shim/`, the hook callback, consulted before libhybris's glibc-ABI tables):
   - **AAPCS64 variadic trampolines** (`aapcs_variadic.S`). Apple arm64 passes variadic arguments on the stack, AAPCS64
     in registers. Each variadic import spills x0-x7 and q0-q7, builds an AAPCS64 `va_list` and calls a normal
     Darwin function.
   - **printf/scanf engine over the AAPCS64 `va_list`** (`bionic_printf.c`): it parses the format, fetches each
     argument by type, and formats each conversion with Darwin `snprintf`. Supports `%Lf` (binary128 → double),
     `%m`, `%n` and wide strings.
   - **Struct and constant translation** (`bionic_libc.c`, `bionic_xlat.c`, `bionic_pthread.c`): everything in
     INVENTORY §3. errno is Darwin's storage, with values translated after failing calls.
   - **Android library stand-ins** (`android_stubs.c`): liblog, libsync, AHardwareBuffer (stubs until M4),
     `eglGetProcAddress`, `android::CallStack`, the MediaTek gpud/gpu_aux/ged no-ops, `__system_property_get`,
     libPVRMtkutils.
   - **Empty ELF stand-ins** for the Android system libraries (`build/stubs/*.so`, built by lld), so the linker's
     DT_NEEDED and verneed processing works unchanged.
   - Table: `shim/mapple_hooks.def` (bionic name → shim function) and the `PASS()` lists for identical-ABI libSystem
     functions in `mapple_hooks.c`.
2. **Device bridge** (`bridge/devices.c`):
   - the Android path namespace (`$ACOMPAT_ROOT`, synthesized `/proc/self/*`);
   - the GPU device backends:
     - `none`: ENOENT;
     - `mock`: the DRM handshake like DDK 1.15 km, then logs and fails every `PVR_SRVKM_CMD`;
     - `xnu` (M3): pass-through to the XNU char devices, same ioctl numbers and structures.
3. **AHardwareBuffer/gralloc ↔ IOSurface bridge** (M4, not started): AHB allocate/describe/lock on IOSurface, a fake
   `native_handle_t` carrying an IOSurface-backed dma-buf stand-in fd, and a `VK_ANDROID_native_buffer` WSI for
   presenting through the MapplePVRMetal drawable path.

### 2.4 Design decisions and why
- **TLS: rewrite the instruction, no kernel change.** XNU never preserves a user TPIDR_EL0 (INVENTORY §1b). Every
  inline use in the closure is the slot-5 stack cookie. TPIDRRO_EL0 already points at a per-thread array whose
  slot 5 is stable. The kernel alternative (a per-thread user TPIDR_EL0) stays on file for runtime-generated code
  or GL TLS slots.
- **16 KiB pages: copy segments, don't map them.** The cost is ~20 MB of private memory for the closure, mostly
  libufwriter. Pages that need W and X:
  - Only `libPVRMtkutils.so` has one (page 0x4000: its .text tail and its .data).
  - macOS refuses RWX without MAP_JIT, so that library is served by the shim (5 trivial functions) instead of
    loaded.
  - On the phone, cs_enforcement is disabled. Whether XNU's W^X policy (`vm_map_protect`, `pmap_cs`) still
    refuses RWX for that process is a kernel policy choice; the shim route avoids the question.
- **Calling convention, beyond varargs:**
  - Non-variadic calls are compatible both ways (x0-x7, v0-v7, x8 indirect result; x18 is unused by the closure).
  - Remaining risk: Apple packs stacked arguments smaller than 8 bytes, while AAPCS64 uses 8-byte slots.
  - Vulkan commands with more than 8 integer arguments, called Darwin→ELF through `vkGet*ProcAddr` pointers, can
    hit this. `tools/vk_abi_check.py` checks every command and PFN in vk.xml (header 354: 763 entry points).
    - 4 of them pass arguments on the stack.
    - Exactly 1 lays them out differently on the two sides: `vkCmdTraceRaysNV`, which this driver does not
      expose.
    - No entry point passes an aggregate by value.
    - So no thunks are needed. Rerun the check when vk.xml moves.
- **C++:** Android's own `libc++.so` is loaded as ELF; it uses `std::__1` with bionic underneath.
  - Exceptions use our own copy of LLVM libunwind 19.1.7 (`third_party/libunwind`, Apache-2.0 WITH
    LLVM-exception, unmodified, built with hidden symbols so it never clashes with libSystem's).
  - The `_Unwind_*` imports of `libc++.so` bind to it.
  - `shim/elf_unwind.c` registers a `__unw_add_find_dynamic_unwind_sections` callback that finds an ELF PC's
    `.eh_frame` through the linker's `dl_iterate_phdr` and `PT_GNU_EH_FRAME`.
  - Mach-O frames keep using dyld's compact unwind, so an exception can cross a Darwin callback.
  - Checked by `build/eh_probe` with `tools/eh_test.cpp` (an Android arm64 library built against Android's
    `libc++.so`). Throw and catch inside ELF works, and so does a throw that unwinds through a Darwin frame
    before being caught in ELF.

## 3. What the kernel side must provide (dependencies)

1. **DDK 1.15 km (`pvrsrvkm`) ported to XNU**, with build options **exactly `SUPPORT_RGX` among the KM bits**. This
   is what the client sends in CONNECT (0x80000010). Version 1.15@6133110 matches the published source (INVENTORY §1a).
   - It needs the services server, the volcanic device layer, the bridge dispatch (`PVRSRVBridgeCall` by group and
     function) and PMR/devmem.
   - The OS layer (`env/linux` → XNU) covers memory, locks, threads, timers, event objects (for
     `EVENTOBJECTWAIT`), and dma-buf → an IOSurface-backed fd type.
2. **Char devices**, specified in [DEVICE-INTERFACE.md](DEVICE-INTERFACE.md) (proposed to the km port):
   - `/dev/dri/renderD128` as a clone device, one connection per open, and `/dev/pvr_sync`.
   - The km defines the Linux ioctls with BSD direction encoding; android-compat's `xnu` backend translates
     (`_IOWR` is identical; `_IOW`/`_IOR` swap bits 30/31; `_IO` gets `IOC_VOID`).
   - **mmap goes through `MAPPLE_PVR_MMAP`/`MAPPLE_PVR_MUNMAP` ioctls**, because XNU refuses `mmap` on character
     devices and non-vnode fds. This covers PMRs and dma-bufs alike.
   - Pollable sync_file fds and dma-buf fds as km fileglobs.
3. **Firmware running.** META boots `rgx.fw` from a firmware heap the GPU can write. Today's blocker (PLAN.md §7):
   **GPU writes never reach DRAM** (reads work). This must be solved before even the first open of the
   render node can succeed: the km boots the firmware (`PVRSRVCommonDeviceInitialise`) on that first open
   (`env/linux/module_common.c:509`), unless it is built with `SUPPORT_FWLOAD_ON_PROBE`.
4. (Optional) The RWX policy (or a per-thread TPIDR_EL0) only if the decisions in §2.4 ever need revisiting.

## 4. metal2vulkan on this driver: the main user-space risk

- metal2vulkan (`steelbrain/metal2vulkan`, `crates/metal2vulkan-runtime/src/floor.rs`) **requires Vulkan 1.3**:
  - `dynamicRendering`, `synchronization2`, `maintenance4`, `subgroupSizeControl`, `shaderDemoteToHelperInvocation`,
    `shaderZeroInitializeWorkgroupMemory`, `robustImageAccess`, and more;
  - `VK_EXT_robustness2` (`nullDescriptor`), `VK_EXT_calibrated_timestamps`, `VK_EXT_line_rasterization`;
  - `KHR_swapchain`;
  - update-after-bind descriptor arrays sized 65 536.
- Render encoders use only `vkCmdBeginRendering`. There is no VkRenderPass path.
- The stock driver is **Vulkan 1.1.170** at the loader level and lacks dynamic rendering, maintenance4, robustness2
  and calibrated timestamps (INVENTORY §5).
- **Decision: patch metal2vulkan (option b).** Both options are estimated in `mapple/gpu/metal2vulkan/MAPPLE.md`:
  - (a) a vk13-on-11 layer: **6.5–8.5 weeks**. Its biggest part is pipeline variants for extended dynamic state 1
    and 2, which the runtime sets as core 1.3. A layer would have to deep-copy every graphics pipeline create
    info to do that.
  - (b) patches to the runtime and translator: **4.5–6 weeks**. The runtime knows its attachments, Metal state
    and descriptor slots. The translator already has profile switches for demote, terminate, zero-init and
    null descriptors.
- Fork at `mapple/gpu/metal2vulkan`: upstream `0c9db49`, branch `mapple/pvr-vk11`, uncommitted. Every change is
  behind `METAL2VULKAN_FLOOR=vk11`.
- **P1 is done:**
  - a 1.1 device is read through its extensions' feature structures, folded into 1.1/1.2/1.3;
  - missing items become named `Capabilities::fallbacks`;
  - a device is refused only for fallbacks not implemented yet.
  - `cargo test -p metal2vulkan-runtime --lib floor`: 39 pass, including the new ones.
- P2–P7 follow: KHR command names, render passes, pipeline variants, null descriptors, SPIR-V 1.4,
  timestamps/subgroups.
- Device limits (subgroup sizes, the 65 536-entry update-after-bind arrays) can only be checked once the kernel
  works.
- The other ports run metal2vulkan on Mesa, not on vendor blobs:
  - MaliMetal's bundle carries `libvulkan_panfrost.dylib` (PanVK), passed as the ICD to `native_bridge_metal_open`.
  - AdrenoMetal (UniXNU) targets Turnip; the tracker's GPU issues are all Adreno/Turnip/Mesa.
  - The tracker has no PowerVR-BXM, libhybris or blob-driver entries.
  - So this port is the first to run metal2vulkan on a vendor blob, and the first on a pre-1.3 driver.

## 5. Milestones

| | milestone | status / effort |
|---|---|---|
| M1 | Load the Vulkan closure on macOS arm64, resolve every import, run the constructors, open the HAL, `vkEnumerateInstanceExtensionProperties` | **done** (§6) |
| M2 | Hardening: iOS build, ELF unwinder for C++ exceptions, stacked-argument check for Vulkan entry points, GL closure stand-ins, `xnu` backend per DEVICE-INTERFACE.md | **done** (§7) |
| M3 | `xnu` device backend against the XNU pvrsrvkm: CONNECT, device-info query, heaps, then `vkEnumeratePhysicalDevices` / `vkGetPhysicalDeviceProperties` on the phone | 2-3 days of user work; blocked on km port + firmware boot |
| M4 | Memory and WSI: dma-buf ↔ IOSurface, AHardwareBuffer on IOSurface, `VK_ANDROID_native_buffer` or plain image + copy to a Metal drawable, sync_file ↔ Metal events | 2-3 weeks |
| M5 | First triangle and compute with the stock Vulkan driver, shader compile through libufwriter/libusc in-process | 1 week after M3/M4 |
| M6 | metal2vulkan fork P2–P7 (§4), MapplePVRMetal bundle (IOAcceleratorES MetalPluginName), backboardd composition | 5–7 weeks |

User-space total after M1: roughly **2-3 months** for one person. Everything after M2 is gated on the kernel side
(§3), whose own estimate is in `mapple/gpu/powervr/PLAN.md`: firmware boot 1-2 weeks once GPU writes work, services
4-8 weeks.

## 6. Milestone 1 result

Run on macOS 26 arm64 (host), `ACOMPAT_DEVICE=none|mock`. Setup: `make`, an Android root with `vendor/` → the stock
vendor tree and `system/lib64/` = `build/stubs/*.so` + `libc++.so`, environment as printed by `make probe-env`.

```
== step 1: load .../vendor/lib64/hw/mt6855/vulkan.mtk.so and its DT_NEEDED closure (constructors run)
OK: HMI tag 0x48574d54 id 'vulkan' name 'IMG Rogue Vulkan HAL' author 'Imagination Technologies' module api 0x1 hal api 0x0
== step 2: hwvulkan open("vk0")
OK: hwvulkan_device_t version 0x1
== step 3: vkEnumerateInstanceExtensionProperties
OK: VkResult 0, 7 instance extensions: VK_KHR_get_physical_device_properties2 VK_KHR_device_group_creation
    VK_KHR_external_memory_capabilities VK_KHR_external_semaphore_capabilities VK_KHR_external_fence_capabilities
    VK_EXT_debug_report VK_EXT_debug_utils
OK: vkEnumerateInstanceVersion = 1.1.170
== step 4: vkCreateInstance (Vulkan 1.1)
[acompat] kernel: open(/dev/dri/renderD128) [backend mock]
[acompat] kernel: PVR_SRVKM_CMD SRVCORE/CONNECT (in 16, out 17 bytes)
[acompat] kernel:   CONNECT in: ClientBuildOptions 0x80000010 DDKBuild 6133110 DDKVersion 0x0001000f (1.15) Flags 0x20
[android E/IMGSRV] :618: PVRSRVBridgeCall: Call to bridge module 1 not enabled in the Server (function 0)
[android E/IMGSRV] :448: OpenServicesDevice: BridgeConnect failed. Error is 37
```

**Where the kernel is first needed: inside `vkCreateInstance`.**
1. The instance creation connects to services: `PVRSRVConnect` → `open("/dev/dri/renderD128")` →
   `DRM_IOCTL_VERSION` / `SET_VERSION` → **`DRM_IOCTL_PVR_SRVKM_CMD` SRVCORE/CONNECT**.
2. Everything before that runs without a kernel: loading, relocation and constructors of all five images,
   the HAL open, instance extension enumeration, `vkEnumerateInstanceVersion`.
3. With no device node, libsrv_um retries `open` for ~60 s (renderD128..), logs `ConnectionCreate() failed`, and
   then faults in `libsrv_um.so+0xa22fc` via `PVRSRVGetMaxDevMemSize`, called from `vulkan.mtk.so+0x67040`: the
   driver uses a connection it never got.
4. It is not yet known whether stock Android behaves the same with no driver. The fault is past the point where
   the kernel is needed.

## 7. Milestone 2 result

- **iOS build:** `make IOS=1` builds `build-ios/{q.so, libandroid-compat.dylib, hwvk_probe, gl_probe, eh_probe}`.
  It uses the Xcode 15.4 iPhoneOS SDK (`-miphoneos-version-min=16.0`) and strips the signatures
  (`codesign --remove-signature`).
  - Darwin gaps fixed in the port: `sys/user.h` and `locale_t` headers, `system()`/`scandirat()`, and
    `__cxa_thread_atexit` (via `_tlv_atexit`).
  - Not run on the phone yet: it was in use by another helper.
- **C++ exceptions:** `eh_probe` passes both checks (§2.4).
- **Stacked arguments:** `tools/vk_abi_check.py` finds no mismatch in anything this driver exposes (§2.4).
- **GL closure:** all three stock GL libraries load, with their libIMGegl, libsrv_um, libusc and libufwriter
  dependencies. That needed about 50 more stand-ins: gpud GL hooks (gated off through `g_gpud_context`), GED,
  gralloc_extra, zlib, `sincosf`, `__strchr_chk`.
  - `eglGetDisplay` works.
  - `eglInitialize` fails at **`WSEGL_InitialiseDisplay: gralloc_open_gralloc()`**: GL needs the gralloc HAL
    (M4) before it ever reaches the kernel.
- **`xnu` backend:** ioctl encoding translation and the mmap/munmap ioctls (DEVICE-INTERFACE.md) are in
  `bridge/devices.c`. They are not exercised until the km exists.

## 8. Status, 29 Nov: metal2vulkan fork and M4 design

- **metal2vulkan fork** (`mapple/gpu/metal2vulkan`, see its MAPPLE.md):
  - P1–P5 and the P7 timestamps are implemented behind `METAL2VULKAN_FLOOR=vk11`: the lower floor, device
    creation on 1.1 with KHR command names, render passes, pipeline variants, null-descriptor omission, and
    host-clock timestamps.
  - The host test mode `vk11-force` reads Mesa lavapipe as the PowerVR driver. Under it, compute and 41 render
    tests pass.
  - P6 (SPIR-V 1.4) is in progress.
- **New finding from that host run:** the PowerVR driver lacks `VK_EXT_shader_viewport_index_layer`. Vertex
  functions writing a layer or viewport index are refused per shader (`Fallbacks::no_output_layer`).
- **M4 / WSI / Metal plugin design:** [M4-WSI-PLUGIN.md](M4-WSI-PLUGIN.md).
  - The ICD shim `libvulkan_pvr.dylib` sits over hwvulkan, with no loader needed by metal2vulkan.
  - Presentation is IOSurface → km dma-buf fd → `import_dma_buf`, with no VkSwapchain on the Metal path.
  - gralloc: `gralloc.rogue.so` is loaded as ELF, with buffers allocated as IOSurface-backed km fds.
  - Fences are implicit IOSurface fences resolved from SYNC_FD.
  - The bundle is `MapplePVRMetal` (`MPVRDevice`), published by the km's `PVRAccelerator : IOAcceleratorES`
    after firmware boot.
  - New km ioctls proposed there: `MAPPLE_PVR_IOSURFACE_FD`, `MAPPLE_PVR_DMABUF_INFO`, `DMABUF_SURFACE`. They
    need agreement in DEVICE-INTERFACE.md.

## 9. Paused, 29 Nov (GPU work stopped for native cellular)

- android-compat (this directory) is unchanged since §7/§8. Its last state: the macOS and iOS builds work, and M1 and
  M2 are done. The km helper owns `bridge/devices.c` and the shim for the phone integration.
- **metal2vulkan fork:** the exact state and the ordered next steps are in `mapple/gpu/metal2vulkan/MAPPLE.md`,
  section "State at the pause".
  - It compiles and its unit tests pass.
  - The first next step is a one-line kind of runtime fix in `floor::shader_extension`, which unblocks the
    translator on 1.1 devices.
- **M4/plugin design:** M4-WSI-PLUGIN.md. Its proposed km ioctls are in DEVICE-INTERFACE.md §6, still unagreed.
- **Pending input:** `pvr-device-caps.txt` from the km helper's connect-only phone run. Check `shaderInt64` and
  `bufferDeviceAddress` there first.

## 10. Resumed, 30 Nov: real PowerVR caps, M4a ICD

- **The real caps against the fork's lower floor:**
  - `pvr-device-caps.txt` comes from the km helper's host harness.
  - With the named fallbacks, the real device passes the fork's floor (details in `metal2vulkan/MAPPLE.md`,
    "Resumed").
  - Gaps the dump revealed: no swapchain, anisotropy, extended gather, Bresenham lines, multi-viewport or
    dual-source blending; 512-thread workgroups; no 64-bit atomics. Each now has a fallback or a per-shader
    refusal.
  - `shaderInt64` and BDA are present.
- **M4a, `icd/libvulkan_pvr.dylib`** (new: `icd/libvulkan_pvr.c`, `tools/icd_probe.c`, Makefile targets
  `libvulkan_pvr.dylib` and `icd_probe_km`):
  - Through the host km harness: ICD interface v5, instance and physical-device enumeration ("PowerVR BXM-8-256",
    1.1.170), with `VK_ANDROID_native_buffer` hidden.
  - **For the km helper:** `vkCreateDevice` faults inside the km in the host harness. The trace is
    `RGXTDMCreateStaticMem` → `PVRSRVMakeLocalImportHandle` → km code at a null+0x20 access. That is past
    connect-only.

## 11. Durable setup (30 Nov)

- **Host probes:** run `. tools/probe-env.sh` after `make`. The Android root is
  `stock/devonn-vendor/gpu-root`; `tools/fetch-vendor-gpu.sh` re-makes it from the stock firmware. The GL
  libraries and `build.prop` are missing until that is run, because the scratchpad purge took them.
- **metal2vulkan toolchain:** `~/open-mapple/.toolchains/rust`, set up through `mapple/gpu/metal2vulkan/env.sh`. The
  test runner is `run-forced.sh` there.
- **Next steps wait for the phone or the coordinator.**
