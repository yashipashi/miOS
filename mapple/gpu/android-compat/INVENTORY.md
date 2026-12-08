# PowerVR vendor userland: inventory (devonn, MT6855, BXM-8-256)

Source: the stock vendor partition of `XT2311-3_DEVONN_RETUS_14_U1TOS34.1-157-5-4` (Android 14), extracted to
`scratchpad/dl/vx` by `scratchpad/tools/getstock.sh`. Android 13 `libc++.so` from the public devonn dump
(`dumps.tadiphone.dev`, `user-13-T1TO33.33-45`): the stock system image was not extracted.
Scripts that produced these numbers: `tools/inventory/{needed,syms,tpidr,ioctls}.py` (read-only, llvm-readelf/objdump).

## 1. Go/no-go checks

### 1a. DDK version: userland and Motorola's published km source match exactly

| | version |
|---|---|
| `libIMGegl.so` string | `1.5 build 1.15@6133110` |
| `libsrv_um.so` | `6133110` as a constant in `.rodata` (0x120ac); `vulkan.mtk.so` loads `0x5d9576` = 6133110 |
| SRVCORE_CONNECT sent by `libsrv_um` (captured by the mock bridge) | `ClientDDKVersion 0x0001000f` (1.15), `ClientDDKBuild 6133110`, `ClientBuildOptions 0x80000010`, `Flags 0x20` |
| km source `MotorolaMobilityLLC/vendor-mediatek-kernel_modules-gpu`, `gpu_rgx/m1.15RTM26133109/include/pvrversion.h` | `PVRVERSION_MAJ 1`, `MIN 15`, `PVRVERSION_BUILD 6133110`, `"Rogue_DDK_Android rogueddk 1.15@6133110"` |

The directory is named `...26133109`, but the build number in the source is 6133110, the same as the userland.
`PVRSRVConnectKM` (`services/server/common/srvcore.c`) checks:
- the DDK version, 1.15 on both sides;
- the build options under `RGX_BUILD_OPTIONS_MASK_KM` = 0xFFFF. The client sends **0x0010**, which is `SUPPORT_RGX` only, so
  the XNU km must be built with exactly `SUPPORT_RGX`. That means no `NO_HARDWARE`, no `PDUMP`, no `SUPPORT_SECURE_ALLOC_KM`,
  no `SUPPORT_SECURE_EXPORT` or `SUPPORT_INSECURE_EXPORT` (bits 5 and 6), no VFP, and no `SUPPORT_WORKLOAD_ESTIMATION`.
  Bit 31 is the UM-only debug/release flag.

The BVNC (35.3.408.101) is checked between the km and the firmware, not the userland. **Verdict: go.** A matching km
source exists and is the one we have.

### 1b. TPIDR_EL0: XNU does not preserve the user value; we don't need it to

- In XNU, `set_thread_registers` (`osfmk/arm64/cswitch.s:177-186`) loads `CPU_NUMBER_GS` into **TPIDR_EL0** and
  `TH_CTH_SELF` (the pthread TSD pointer) into **TPIDRRO_EL0** on every context switch. `locore.s:949-950` writes the
  CPU number into TPIDR_EL0 again on the return-to-user path. Nothing saves a user-written TPIDR_EL0.
  `machine_machdep.h:35` documents this: "current CPU number in the low 12 bits of TPIDR_EL0".
- Darwin user space only reads TPIDR_EL0, through `_os_cpu_number()` (libsyscall `os/tsd.h`), which libmalloc and
  libdispatch use for per-CPU caches. It never writes it.
- Bionic code reads TPIDR_EL0 inline. In the closure the only use is the stack-protector cookie, `ldr xN, [tp, #0x28]`
  (TLS slot 5):

| library | `mrs TPIDR_EL0` | first use = `[tp,#0x28]` | other (pointer kept in a register or on the stack, later `+0x28`) |
|---|---|---|---|
| vulkan.mtk.so | 38 | 28 | 10 |
| libsrv_um.so | 37 | 35 | 2 |
| libusc.so | 8 | 7 | 1 |
| libufwriter.so | 5568 | 5079 | 489 |
| libc++.so (A13) | 377 | 356 | 21 |
| libIMGegl.so | 9 | 8 | 1 |
| libGLESv2_mtk.so | 149 | 130 | 19 |

No library writes a TLS slot inline. None has a `PT_TLS` segment, so there is no ELF TLS. None uses x18
(XNU clears x18 on context switch unless the task is entitled).

**What we do, with no kernel change:** when an image is loaded, the loader rewrites each `mrs Xt, TPIDR_EL0` in the
executable segments to `mrs Xt, TPIDRRO_EL0`. Bionic slot *n* then reads Darwin TSD slot *n*. Slot 5
(`__TSD_RETURN_TO_KERNEL`) is per thread and stable, which is all a stack-protector cookie needs. This is verified:
the whole closure runs its constructors and Vulkan entry points on macOS with the stack checks active.

**The kernel change, if it is ever needed** (for example to run code generated at runtime, which the rewrite cannot
see, or real bionic TLS slots for GL):
1. Add `thread->machine.user_tpidr` and an `ARM_MACHINE_THREAD_USER_TPIDR` flag.
2. Add a way to set them: a `thread_set_state` flavour or a machdep syscall.
3. Load `user_tpidr` instead of `CPU_NUMBER_GS` when the flag is set, in both `set_thread_registers` and
   `locore.s:949`.
4. Because user code can `msr TPIDR_EL0` itself, also save TPIDR_EL0 on exception entry from EL0 for flagged threads.
5. Give flagged threads' TLS blocks 4 KiB alignment, so `_os_cpu_number()` reads 0 instead of junk.

## 2. Libraries and the DT_NEEDED closure

The Vulkan HAL is `/vendor/lib64/hw/vulkan.mtk.so`, which exports `HMI`. It is `hwvulkan_module_t`, id "vulkan",
name "IMG Rogue Vulkan HAL", author Imagination Technologies.

| library | size | exports | imports | role | android-compat |
|---|---|---|---|---|---|
| hw/mt6855/vulkan.mtk.so | 846 KB | 2 | 181 | Vulkan ICD (HAL) | ELF |
| mt6855/libsrv_um.so | 2.6 MB | 310 | 119 | services client: bridge, devmem, sync | ELF |
| mt6855/libusc.so | 2.1 MB | 25 | 37 | USC (Volcanic) compiler back end | ELF |
| mt6855/libufwriter.so | 14.2 MB | 32 | 258 | SPIR-V/GLSL front end (LLVM inside), C++ | ELF |
| libc++.so (system) | 717 KB | 2159 | 135 | NDK-ABI `std::__1` | ELF, from the A13 dump |
| mt6855/libPVRMtkutils.so | 16 KB | 34 | 42 | MediaTek glue (log, RAM class, gralloc module) | **served** (see DESIGN §2.4) |
| libgpud, libgpu_aux, libged, libgralloc_extra | | | | MediaTek debug, AUX conversion, DVFS hints, gralloc | served (no-ops) |
| egl/mt6855/libEGL_mtk, libGLESv2_mtk, libGLESv1_CM_mtk, mt6855/libIMGegl | 12 KB / 1.9 MB / 0.8 MB / 0.4 MB | | | GL stack (later milestone) | not loaded yet |

Closures:
- **Vulkan:** `vulkan.mtk.so` → libsrv_um, libusc, libufwriter, libPVRMtkutils, libm, liblog, libnativewindow,
  libhardware, libdl, libEGL, libgralloc_extra, libgpu_aux, libged, libgpud, libsync, libc.
  - libufwriter → libc++.
  - libPVRMtkutils → libc++, libbase, libutils, libcutils, libhidlbase, libhidlmemory, libgralloctypes,
    libvndksupport, libutilscallstack, libgralloc_metadata.
  - The MediaTek helpers pull in HIDL mapper 2.0-4.0, libdpframework, libion, libdmabufheap and
    vendor.mediatek.hardware.mms. android-compat serves all of these as empty ELF stand-ins, so none of that tree
    is loaded.
- **GL:** `libGLESv2_mtk` → libIMGegl, libsrv_um, libufwriter, libusc, libPVRMtkutils, plus the same Android set.
  libIMGegl adds libz.

## 3. Imports of the Vulkan closure

There are 313 undefined symbols that no image in the ELF set defines. By version tag:

| tag | count |
|---|---|
| LIBC | 265 |
| LIBC_N | 2 |
| LIBC_O | 2 |
| LIBC_P | 5 |
| LIBC_R | 8 (the `_Unwind_*` that libc++ takes from libc) |
| LIBNATIVEWINDOW | 6 |
| LIBLOG | 1 |
| LIBVNDKSUPPORT | 1 |
| unversioned (MediaTek helpers, libsync, `eglGetProcAddress`, `android::CallStack`) | 23 |

After the hook tables (DESIGN §2.3), 296 come from the Darwin table and 17 from libhybris's (mutex, cond, rwlock,
`pthread_create`). Nothing is left unresolved.

Groups that need more than pass-through:
- **Variadic** (AAPCS64 passes them in registers, Darwin on the stack): `printf`, `fprintf`, `snprintf`, `sprintf`,
  `sscanf`, `swprintf`, `syslog`, `open`, `fcntl`, `ioctl`, `__android_log_print`, `MTKLogPrintf`.
- **AAPCS va_list consumers** (va_list is a 32-byte struct, not `char *`): `vsnprintf`, `vfprintf`, `vasprintf`, `vsscanf`,
  `__vsnprintf_chk`, `__vsprintf_chk`.
- **Struct layouts:**
  - `stat`/`fstat`/`lstat`: asm-generic 128-byte `struct stat`.
  - `uname`: 6×65 bytes.
  - `sigset_t`: 8 bytes.
  - `mbstate_t`: 8 bytes vs Darwin's 128.
  - `pthread_key_t`: int vs unsigned long.
  - `pthread_once_t`: int vs 16 bytes.
  - `pthread_{mutex,cond}attr_t`: long vs 16 bytes.
  - `pthread_{mutex,cond,rwlock}_t`: 40/48/56 bytes, handled by libhybris's pointer-in-object scheme.
  - `long double`: binary128, in `strtold`, `strtold_l`, `wcstold` and the printf `%Lf` conversion.
- **Constants:**
  - `open` flags (`O_CREAT` 0100, `O_CLOEXEC` 02000000, ...).
  - `mmap` flags (`MAP_ANONYMOUS` 0x20).
  - `fcntl` commands (`F_DUPFD_CLOEXEC` 1030).
  - `clock_gettime` clock ids.
  - `sysconf` names (`_SC_PAGESIZE` 0x27, `_SC_NPROCESSORS_ONLN` 0x61).
  - `getrlimit` resources.
  - locale categories and masks.
  - errno numbers above 34, and 11 (EAGAIN).
  - `dlopen` flags (`RTLD_GLOBAL` 0x100).
- **Process and IPC, not available:** `fork`, `execv`, `execve`, `posix_spawn*`, `wait`, `waitpid` (libufwriter has an
  external-compiler path), and the sockets `socket` (AF_UNIX SEQPACKET to logd), `connect`, `sendmsg`, `recvmsg`.
- **Data symbols:** `stdin`, `stdout`, `stderr`, `environ`. bionic exports these as `FILE*` variables.

## 4. Devices, ioctls, files

From `libsrv_um.so`. Request numbers come from the call sites; names from DDK 1.15 `pvr_drm.h`,
`pvr_fd_sync_kernel.h`, `linux_sw_sync.h` and `drm.h`:

| node / call | ioctl | meaning |
|---|---|---|
| `/dev/dri/renderD%d` (scans 128 upward, then `/dev/dri/card%d`) | `0xc0406400` DRM_IOCTL_VERSION | expects name "pvr" |
| | `0xc0106407` DRM_IOCTL_SET_VERSION | 8 call sites, in `PVRSRVConnect` and `PVRSRVGetCacheCoherencySupport` |
| | `0xc0206440` **DRM_IOCTL_PVR_SRVKM_CMD** | `{bridge_id, func_id, in_ptr, out_ptr, in_size, out_size}`; every services call (~25 bridge groups) |
| | `mmap(fd, PMR offset)` | CPU mapping of GPU allocations (PMR) |
| `/dev/pvr_sync` | `0x40205704` PVR_SYNC_IOC_RENAME; `0x5705` PVR_SYNC_IOC_FORCE_SW_ONLY | |
| SW timelines | `0xc0305700` / `0x80085701` (`'W'` 0 and 1, `PVR_SW_SYNC_IOC_*`) | `PVRSRVSWFenceCreateI`, `PVRSRVSWTimelineAdvanceI` |
| sync_file fds | `sync_wait`/`sync_merge` via libsync; `poll` | fences are fds |
| dma-buf fds | DMABUF bridge (group 11) + `mmap` | import/export of external memory (`EXT_external_memory_dma_buf`, AHB) |

Files:
- `/proc/self/cmdline`, `/proc/self/task/%d/comm`, `/proc/self/fd/%d` (readlink, diagnostics only).
- `/vendor/etc/powervr.ini` (AppHints, optional).
- `/vendor/lib64/libmpvr.so`.
- `/data/vendor/.img/` and `/data/local/tmp/` (shader cache, debug dumps).

Sockets: `socket(AF_UNIX, SOCK_SEQPACKET|SOCK_CLOEXEC)` twice, for logd and the GED/MTK socket.

GL only:
- libged: `/proc/ged` (ioctl `ged_bridge`), `/d/ged/hal/gpu_utilization`, `/vendor/etc/ged_wl.cfg`.
- libgralloc_extra: ion (`ion_alloc`/`ion_import`, custom ioctls).
- libIMGegl: `/sys/kernel/tracing/trace_marker`.

## 5. Vulkan level of the stock driver

- Loader level: `vkEnumerateInstanceVersion` = **1.1.170**, measured through android-compat.
- 7 instance extensions:
  - `VK_KHR_get_physical_device_properties2`
  - `VK_KHR_device_group_creation`
  - `VK_KHR_external_{memory,semaphore,fence}_capabilities`
  - `VK_EXT_debug_report`
  - `VK_EXT_debug_utils`
- Device extensions, from the strings in `vulkan.mtk.so`; the device itself cannot be queried without the kernel:
  - Present: `timeline_semaphore`, `synchronization2`, `buffer_device_address`, `descriptor_indexing`,
    `vulkan_memory_model`, `spirv_1_4`, `create_renderpass2`, `imageless_framebuffer`, `custom_border_color`,
    `push_descriptor`, `line_rasterization`, `host_query_reset`, `scalar_block_layout`,
    `pipeline_creation_cache_control`, `image_robustness`, `external_memory_dma_buf`, `ANDROID_native_buffer`.
  - Missing: `dynamic_rendering`, `maintenance4`, `robustness2`, `calibrated_timestamps`, `extended_dynamic_state`,
    `shader_demote_to_helper_invocation`, `zero_initialize_workgroup_memory`, `subgroup_size_control`.
