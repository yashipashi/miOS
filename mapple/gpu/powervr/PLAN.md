# PowerVR on devonn (MT6855): facts, status, plan

Status as of 25 Nov 2026 (first night). Kernel side: `kernel/mediatek/common/iokit/Kernel/arm/PVRGPU.cpp`
(boot-args `mp_pvr=1`, `mp_pvr_vgpu=1`, `mp_pvr_off=1`; ADT node `rgx` in `device/motorola/devonn/adt.py`).
See "Status" at the end for what ran on the phone.

## 1. The hardware

| | |
|---|---|
| GPU | Imagination **BXM-8-256**, BVNC **35.3.408.101** (stock DDK `include/config_kernel_user_mt6855.h`: `RGX_BVNC_CORE_KM_HEADER "cores/rgxcore_km_35.3.408.101.h"`; `pvrsrvkm_mt6855_sec.ko` and `vulkan.mtk.so` strings "BXM-8-256", "PowerVR B-Series") |
| Architecture | **Volcanic** (the DDK Makefile: `MTK_PLATFORM=mt6855 → PVR_ARCH := volcanic`; hwdefs in `hwdefs/volcanic/km`). Not Rogue. `RGX_FEATURE_ALBIORIX_TOP_INFRASTRUCTURE`, `MMU_VERSION 4`, 40-bit VA and PA, 1 SPU, 1 cluster, SLC 128 KiB, `FBCDC_ARCHITECTURE 6` |
| FW processor | **META MTP219** (`RGX_FEATURE_META (MTP219)`, coremem 96 KiB, META DMA); the stock `rgx.fw` is a META LDR image ("Secondary loader stub 1.0.0.5", built from `rgxmetafirmware_t0.elf`) |
| Registers | `rgx@13000000`, 1 MiB; IRQ GIC SPI 0x10d (269) level high; `clock-frequency` 480 MHz |
| ID registers | `RGX_CR_CORE_ID` 0x0020 (64-bit B.V.N.C), `CLK_CTRL0` 0x0000, `SOFT_RESET` 0x0100, `SYS_BUS_SECURE` 0xa100 |
| Power domains | SPM (0x1c001000) PWR_CON: MFG0 0xeb8 (on after LK: `c000224d`), MFG1 0xebc, MFG2 0xec0 (off: `00001112`); ack in PWR_CON bits 31:30; SRAM_PDN bit 8 / ack bit 12. MFG2+ (shader cores) are switched by the GPU's own HWAPM (MFG_TOP 0xc00..0xc34). AOC: `SOC_BUCK_ISO_CON` 0xf30 bits 9/10 under `SPM_SEMA_M4` 0x6ac. Bus protection: INFRACFG_AO MD0 0xca0 (bits 0-3) and EMISYS0 0xc60 (bits 18,19) |
| Clocks | MFG_PLL ctrl 0x13fa0000: MFGPLL CON0 0x008 / CON1 0x00c (posdiv 26:24, PCW 21:0, Fin 26 MHz; off after LK), MFGSCPLL 0x038; mux `MFG_RPC_AO_CLK_CFG` 0x13f91034 bit 4 core / bit 5 park (1 = PLL, 0 = sub; both 0 after LK) |
| Rails | VGPU = MT6363 **VBUCK5** (EN 0x240 bit 5, VOSEL 0x251, 6.25 mV/step), VSRAM = MT6369 VSRAM_CORE (shared, always on). MT6363/MT6369 are on SPMI: `MTKSpmi.cpp` (other agent) gives `mtk_spmi_read/update`; VBUCK5's EN bit is in its allowlist for PVRGPU |
| GPUEB | RISC-V microcontroller at 0x13c00000 (SRAM 0x13c40000, holds code after LK: `0ac0006f` = `jal`), mailbox 0x13c5fd80/0x13c62000; on the stock phone *it* does GPU power, DVFS and (secure build) firmware boot, by IPI from Linux (`gpufreq_power_control` → `CMD_POWER_CONTROL` on `IPI_ID_GPUFREQ`) |

Sources: stock DT (`stock.dts`), Motorola kernel-mtk `android-14-release-u1tos34.1-157-5-13`
(`drivers/gpu/mediatek/gpufreq/v2/gpufreq_mt6855.c`, `drivers/soc/mediatek/mtk-scpsys-mt6855.c`,
`include/linux/regulator/mt6363-regulator.h`, all GPL-2.0: facts only), Imagination DDK m1.15RTM26133109 from
`MotorolaMobilityLLC/vendor-mediatek-kernel_modules-gpu` (`gpu_rgx/`, kernel files **Dual MIT/GPLv2**; MediaTek's
`rgx_mtk/mt6855/mtk_mfgsys.c` is GPL-2.0).

## 2. Firmware

- **linux-firmware has nothing for this core.** `powervr/` holds only `rogue_33.15.11.3_v1.fw` (AXE-1-16M),
  `rogue_36.52.104.182_v1.fw` (BXM-4-64), `rogue_36.53.104.796_v1.fw` (BXS-4-64)
  (https://gitlab.com/kernel-firmware/linux-firmware/-/blob/main/WHENCE). No Volcanic firmware exists upstream.
- **Stock firmware**: `stock/devonn-vendor/firmware/rgx.fw` (118784 bytes, META LDR) + `rgx.sh` (707444 bytes,
  the firmware's USC shader binaries). DDK **1.15 RTM @ 6133109** (path string
  `m1.15RTM26133109/rogue/binary_mt6855_user/.../rgxmetafirmware_t0.elf`). It speaks the DDK 1.15 FWIF
  (`rgx_fwif_km.h` of that tree), not the upstream Linux driver's FWIF (which is a later Rogue-only interface,
  `pvr_rogue_fwif.h`, "1.1.OS@6976702"). **Not usable with the upstream driver**; usable with a port of the DDK km.
- Stock runs `pvrsrvkm_mt6855_sec.ko` (`SUPPORT_TRUSTED_DEVICE`): Linux hands the firmware image to GPUEB
  (`CMD_SECGPU_SET_FWIMG`, `MTKTDSendFWImage`), which places it in protected memory and starts META. Whether the
  AP may start META itself (non-secure DDK build, `SYS_BUS_SECURE` 0xa100, GPU MPU through `IPI_ID_GPUMPU`) is the
  first thing to find out in step 3 below.

## 3. Kernel driver: what is done, what comes next

Done (PVRGPU.cpp, ~300 lines): ADT node, IOKit match, register maps, the AP-side power-on (VGPU via SPMI, AOC,
MFG1 MTCMOS, bus protection), the ID read, an optional power-down. Never touches RGX without the MFG1 ack.

Next, in order (each a test on the phone):

1. **Power and clock**: MFGPLL on at a low OPP (e.g. 390 MHz: PCW per `__gpufreq_calculate_pcw`, posdiv 4),
   mux to PLL, HW DCM / HWAPM / transaction-merger values from `gpufreq_mt6855.c`; check with the fmeter
   (0x13fa0200). Alternative if AP-side power proves fragile: speak GPUEB's IPI (`IPI_ID_GPUFREQ`,
   `CMD_INIT_SHARED_MEM` then `CMD_POWER_CONTROL`), which is how stock does it — needs the tinysys mbox protocol
   and GPUEB's reserved memory, ~2 days.
2. **Soft reset and META slave port**: `RGX_CR_SOFT_RESET`, `META_SP_MSLVCTRL0/1`, read META core registers; tells
   whether the AP has access or the secure configuration blocks it (`SYS_BUS_SECURE`).
3. **Firmware boot**: port the DDK's `rgxfwimageutils.c`, `rgxstartstop.c` (volcanic), `rgxinit.c` firmware
   layout, the volcanic MMU (`rgxmmuinit.c`, MMU v4 page tables, 40-bit), FW heap, `RGXFWIF_INIT`, kernel CCB,
   firmware trace buffer; boot META from `rgx.fw` and see the FW trace / health check. This is the "is it alive
   (firmware)" milestone. Estimate: 1-2 weeks.
4. **Services**: the bridge (`generated/volcanic/*_bridge`, ~25 bridges: srvcore, mm, cmm, sync, rgxta3d, rgxtq2,
   rgxcmp, rgxkicksync, dmabuf, ...), PMR/devmem (`physmem_osmem`), sync prims, CCBs, render contexts. The DDK
   services server is ~190k lines of C; most is OS-independent (`services/server/common`, `devices/volcanic`) and
   needs an OS layer (`env/linux` → an XNU `osfunc`): memory, locks, threads, timers, dma-buf → IOSurface.
   Estimate: 4-8 weeks to first submitted job.

The upstream Linux driver (drivers/gpu/drm/imagination, "GPL-2.0-only OR MIT", so portable) is the cleaner code
to model the XNU structure on (pvr_fw.c, pvr_fw_meta.c, pvr_fw_startstop.c, pvr_mmu.c, pvr_vm.c are ~10k lines),
but it is **Rogue-only**: register map, FWIF, MMU v1 page tables, supported BVNC list
(`pvr_device.c: 33.15.11.3, 36.52.104.182, 36.53.104.796`) and firmware. Using it for a Volcanic core means
rewriting its register/FWIF/MMU layers from the DDK's volcanic headers, and still needing a firmware that speaks
its FWIF (only Imagination can build one).

## 4. User space: three options

### (a) Upstream: Linux powervr uapi + Mesa powervr Vulkan + metal2vulkan

- Mesa (here `external/mesa`, 26.2.6) builds its powervr Vulkan driver **for `rogue` only**
  (`src/imagination/vulkan/meson.build: foreach arch : ['rogue']`); there are Volcanic csbgen XMLs
  (`src/imagination/csbgen/volcanic`: cdm, ipf, lls, pbestate, pds, texstate) but no Volcanic USC compiler (PCO
  targets the Rogue ISA), no Volcanic device info (`common/device_info` lists bxm-4-64, bxs-4-64, axe-1-16m,
  ge/gx...), no Volcanic job submission.
- The kernel uapi Mesa's `winsys/powervr` expects is upstream `pvr_drm.h` (DEV_QUERY, CREATE_BO, VM_MAP, CREATE_CONTEXT,
  SUBMIT_JOBS with geometry/fragment/compute/transfer job streams, sync objects) — easy to mirror over IOKit as
  MappleGPU does for Panfrost — but it is served by a Rogue FWIF on a Rogue firmware.
- **Verdict**: blocked twice for this GPU: no Volcanic firmware with the upstream FWIF, no Volcanic shader compiler.
  Only realistic if Imagination upstreams Volcanic (watch dri-devel / mesa `src/imagination` for 35.x / "volcanic").
  Effort if we did the compiler ourselves: many months. Not recommended now.

### (b) DDK km (matches stock rgx.fw) ported to XNU + Mesa powervr on the "pvrsrvkm" winsys

- Kernel: port the DDK 1.15 services server (Dual MIT/GPLv2; keep the headers, credit Imagination) to XNU, behind
  an IOKit user client carrying the bridge calls (`DRM_IOCTL_PVR_SRVKM_CMD`: bridge group, function id, in/out
  buffers) — a thin transport, the bridge code is generated. Firmware = stock `rgx.fw`/`rgx.sh`.
- User space: Mesa still has `src/imagination/vulkan/winsys/pvrsrvkm` (built with `-Dimagination-srv=true`), but
  it targets services **1.17 build 6256262** (`pvr_srv_bridge.h: PVR_SRV_VERSION_MIN 17`) and, again, Rogue only
  (Rogue job/firmware structures, Rogue compiler). Bridge function tables differ between 1.15 and 1.17 (ids and
  some structs) — adaptable, but the compiler gap of (a) remains.
- **Verdict**: kernel part is the right kernel for this GPU (it is what the firmware speaks); the Mesa user part
  does not run Volcanic. So (b) only makes sense paired with the vendor user space, i.e. option (c).

### (c) The stock closed user space on iOS through a libhybris-style layer (user's option)

What the stock Vulkan stack is (vendor `lib64`, arm64 bionic ELF):
`hw/mt6855/vulkan.mtk.so` (846 KB) → `libsrv_um.so` (2.6 MB, services client + bridge), `libusc.so` (2.1 MB, USC
compiler back end), `libufwriter.so` (14 MB, the SPIR-V/GLSL front end, uses libc++), `libPVRMtkutils.so`, plus
MediaTek helpers `libgpud.so`, `libgpu_aux.so`, `libged.so`, `libgralloc_extra.so`.

1. **Imports.** Across vulkan.mtk.so + libsrv_um + libusc + libufwriter: 319 undefined symbols not provided
   inside the set, 103 of them C++ (`_Z...`, libc++ of Android NDK ABI, `std::__1`), the rest bionic libc/libm
   (pthread, stdio, string, math, mmap, ioctl, dlopen, sockets, `__system_property_get`, `__android_log_print`,
   `*_chk` fortify functions, `posix_spawn`, `fork`/`execve`), `libnativewindow` (`AHardwareBuffer_*`: 6),
   `libsync` (`sync_merge`, `sync_wait`), `eglGetProcAddress`. From the MediaTek helpers only: libgpud 11
   functions (`gpudInitialize`, `gpudVkHack*`, can be no-ops), libgpu_aux 7 (`GpuAux*`, AUX/AFBC-like conversion,
   no-op), libPVRMtkutils 5 (`MTKLogPrintf`, `MTK_Is*RamDevice`, `mtk_gralloc_get_module`). HIDL/gralloc-mapper
   libraries are only needed by those helpers, which we replace with stubs.
2. **Kernel interface.** `libsrv_um.so` opens `/dev/dri/renderD%d` (or `/dev/dri/card%d`) and issues
   `DRM_IOCTL_PVR_SRVKM_CMD` (one ioctl carrying bridge id/function + in/out buffers; DRM_COMMAND_BASE + 0, plus
   the DRM version/get-unique ioctls), and `/dev/pvr_sync` (`PVR_SYNC_IOC_RENAME`, sync-file `SYNC_IOC_MERGE`).
   Memory export/import by dma-buf fds (`dmabuf_bridge`), mapping by `mmap` of the render node with PMR offsets.
   So the kernel needed is exactly option (b)'s DDK 1.15 km, exposed as a BSD character device
   `/dev/dri/renderD128` (cdevsw with ioctl + mmap, XNU has those) and `/dev/pvr_sync`; dma-buf fds need an XNU
   stand-in (a fileglob type wrapping an IOSurface / memory descriptor).
3. **libhybris** (github.com/libhybris/libhybris; Apache-2.0 for most, its linker is from bionic: BSD) gives:
   a bionic-compatible ELF linker (`hybris/common/*/linker.cpp`, versions for N..Q), a hooks table mapping ~800
   bionic symbols onto glibc (`hooks.c`), pthread struct translation (bionic `pthread_mutex_t` 4 bytes vs glibc
   40), property emulation, EGL/GLES/Vulkan wrappers. iOS gaps:
   - **TLS**: bionic code reads its TLS slots at fixed offsets from `TPIDR_EL0` (`__get_tls()`: slot 1 = thread
     id, `TLS_SLOT_ERRNO`, stack guard at slot 5, `TLS_SLOT_BIONIC_TLS`), and the vendor code is compiled with
     those inline reads: 75 `mrs ..., tpidr_el0` in vulkan.mtk.so + libsrv_um.so alone. Darwin keeps its TSD in
     `TPIDRRO_EL0` and **XNU writes the CPU number into `TPIDR_EL0` on every exception return**
     (`osfmk/arm64/locore.s` ~line 950, `cswitch.s set_thread_registers`; user space reads it for the CPU number).
     We control the kernel: add a per-thread "user TPIDR_EL0" (a thread_set_state flavour or a new syscall),
     restored instead of the CPU number for threads that set it; the shim gives each thread that enters vendor
     code a bionic-layout TLS block (slots: self, thread id, errno, stack guard at slot 5, bionic TLS). No PT_TLS
     segments in vulkan.mtk.so / libsrv_um / libusc / libufwriter (checked), so no ELF TLS to emulate there.
   - **Calling convention**: Apple arm64 differs from AAPCS64 for variadic functions (Apple passes all variadic
     arguments on the stack) and for narrow argument extension (callee- vs caller-extended). Every variadic
     import (`printf` family, `ioctl`, `open`, `fcntl`, `__android_log_print`, `syslog`...) needs a hand-written
     AAPCS64-side shim (va_list layouts differ too: AAPCS64 struct vs Apple `char *`). `ioctl`/`open`/`fcntl`
     are easy (fixed extra argument); the printf family must be reimplemented on an AAPCS `va_list`. Non-variadic
     calls are compatible; x18 (Apple's reserved platform register) is not used by the four main vendor libraries
     (0 occurrences in their disassembly), so no save/restore is needed for them.
   - **pthread/futex**: bionic mutex/cond are futex-based 4-/48-byte objects; shim them onto Darwin pthreads
     (libhybris's approach: pointer to a heap object inside the bionic object) or implement futex in our kernel
     (`ulock_wait`/`ulock_wake` already exist in XNU: `__ulock_wait2` maps well onto `FUTEX_WAIT`).
   - **Signals**: vendor code installs few handlers (`sigaction` for crash dumps): stub. `fork`/`execve`/
     `posix_spawn` (used by libufwriter for an external compiler path?) — return failure.
   - **Code signing**: per the user, code signing is being disabled device-wide in our kernel/AMFI, so `mmap`
     of ELF text `PROT_EXEC` works; the shim's own loader can then map segments directly.
   - **errno**, `stdin/stdout/stderr` (bionic `__sF` array), `__errno()`, `environ`, `__system_property_get`
     (fake properties: `ro.hardware.vulkan`, `vendor.debug.gpu.*`): table entries.
   - **C++**: libufwriter/libPVRMtkutils need Android's `libc++.so` (NDK `std::__1` ABI) — ship Android's own
     `libc++.so` from the stock system image and load it through the same ELF loader (it only needs bionic).
4. **Vulkan level.** The stock driver reports 75 extensions incl. `KHR_timeline_semaphore`, `KHR_synchronization2`,
   `KHR_buffer_device_address`, `EXT_descriptor_indexing`, `KHR_vulkan_memory_model`, `KHR_spirv_1_4`,
   `KHR_create_renderpass2`, `KHR_imageless_framebuffer`, `EXT_custom_border_color`, `KHR_push_descriptor`,
   `EXT_external_memory_dma_buf`, `KHR_external_*_fd`, `ANDROID_native_buffer` — a Vulkan 1.1-1.2 class device. No
   `KHR_dynamic_rendering`, no `EXT_extended_dynamic_state*`, no `EXT_robustness2`, no
   `KHR_shader_float_controls2`. metal2vulkan (the Rust runtime used by UniXNU/AdrenoMetal, MIT, on Turnip, and
   Dracen-W/MaliMetal, GPL-2.0, on PanVK; metal2vulkan itself GPL-2.0-or-later OR LGPL-3.0-or-later; AIR → SPIR-V)
   runs on Turnip/PanVK, which have dynamic rendering and extended dynamic state; whether it has a render-pass
   path for drivers without them must be checked in its source before committing. Images to the screen: our
   IOSurface → the vendor driver needs an external-memory import (dma-buf fd path in `libsrv_um` →
   our dma-buf stand-in) and a WSI replacement (`VK_ANDROID_native_buffer` path with a fake `ANativeWindowBuffer`
   wrapping an IOSurface, or plain image + copy).
5. **Effort**: kernel = option (b)'s DDK port plus a BSD char-device front (6-10 weeks to first frame including
   firmware boot), user = ELF loader + bionic shim (libhybris linker reuse, ~300 symbols, variadic and TLS work:
   2-4 weeks), WSI/IOSurface glue (1-2 weeks), metal2vulkan integration as a Metal plugin (MetalPluginName on an
   IOAcceleratorES, like MappleGPU.cpp: 2-4 weeks). Total ~3-5 months for one person; the risk is concentrated in
   (i) the firmware boot under the secure configuration and (ii) metal2vulkan's needs vs a Vulkan 1.1/1.2 driver.
   It is the only option that gives *full* shader compilation for this Volcanic GPU without writing a compiler.

### Comparison

| | (a) upstream | (b) DDK km + Mesa pvrsrvkm | (c) DDK km + vendor user space (hybris) |
|---|---|---|---|
| Firmware | none exists for 35.x | stock rgx.fw | stock rgx.fw |
| Shader compiler for Volcanic | none (write one) | none (write one) | vendor libusc/libufwriter |
| Kernel work | rewrite Rogue driver for Volcanic | port DDK km | port DDK km + char-device/dma-buf front |
| User work | Mesa Volcanic + metal2vulkan | Mesa Volcanic + bridge 1.15 | ELF/bionic shim + WSI + metal2vulkan |
| Licences | MIT/GPL dual | DDK km dual MIT/GPLv2; Mesa MIT | DDK km dual; vendor libs proprietary (ship from the phone, don't redistribute) |
| Realistic | no (years) | no (compiler) | yes (months) |

Recommendation: kernel bring-up following the DDK (it is needed by (b) and (c) alike): power/clock → META boot
with the stock rgx.fw → services bridge. In parallel, a host-side prototype of the ELF/bionic shim that loads
`vulkan.mtk.so` on macOS/iOS user space against a mock kernel device, to measure the shim gaps early.

## 5. Metal plugin plumbing (shared by every option)

The Mali path (`mapple/gpu/mali`) is *not* metal2vulkan: it is a Metal front end (`driver/metal`, VMDevice) on
Mesa Panfrost (Gallium) with an AIR → NIR translator, loaded because `MappleGPUAccelerator` (an
`IOAcceleratorES`, MappleGPU.cpp) publishes `MetalPluginName = MappleMTLDriver`, `MetalPluginClassName = VMDevice`
and Metal loads `/System/Library/Extensions/MappleMTLDriver.bundle`. For PowerVR: PVRGPU publishes its own
`IOAcceleratorES` with e.g. `MetalPluginName = MapplePVRMetal`; the bundle hosts metal2vulkan + the Vulkan driver
(option c: the hybris loader inside the bundle). Since Mesa powervr has no Gallium driver, the Mali front end
cannot be reused directly; metal2vulkan is the reusable front end.

## 6. Status (25 Nov 2026, image `boot-pvr2.img`: `mp_spmi=1 mp_pvr=1 mp_pvr_vgpu=1 mp_pvr_clk=1`)

The GPU is alive under our kernel (`evidence/usblink-20261125T013801Z-pvr2.log`):

```
PVR: at start: MFG0/1/2 PWR_CON c000224d 00001112 00001112, ... BUCK_ISO 00011711, CLK_CFG 00000040, MFGPLL CON0 ff03f47c CON1 02127627, IFR MD0 en 00000000 EMISYS0 en 000c0000
PVR: VGPU (MT6363 VBUCK5): EN reg 0xdf (off), VOSEL 0x60 = 600000 uV
PVR: VGPU enable: 0, EN reg now 0xff
PVR: MFG1 on (PWR_CON c000000d)
PVR: RGX_CR_CORE_ID 0023000301980065: BVNC 35.3.408.101 (BXM-8-256, ...)
PVR: CLK_CTRL0 2a80020000020200 CLK_STATUS0 0000000000000000 SOFT_RESET 0000000000000000 SYS_BUS_SECURE 00000001
PVR: MFGPLL on at 479999 kHz (CON0 ff03f47d CON1 02127627 CON3 80000001), CLK_CFG 00000070
```

- LK leaves VGPU (VBUCK5) **off** at a 0.60 V setting; without it MFG1 never acks (first poke test). With it
  on, the AP-side sequence of gpufreq_mt6855.c works; the phone then boots to userland as usual.
- MFGPLL: LK programmed 480 MHz (posdiv /4) but left it off; turned on and both muxes moved to it. Note 480 MHz at
  0.60 V is above the OPP table's pairing (to check against `gpufreq` OPP table before running work; lower the PCW
  or raise VOSEL — VOSEL is not in the SPMI allowlist yet).
- Link probes afterwards (`scratchpad/gpu/pvr2-meta.txt`): `SYS_BUS_SECURE` (0x1300a100) **is writable from the
  AP** (1 → 0), and the **META slave port works**: `MSLVCTRL1` = 0x07000040 (ready, port idle), META
  `CORE_ID` (0x04831000) = **0x141e0203**, T0 `TXENABLE` (0x04800000) = 0x0201c032 (thread 0 stopped). So the AP
  can, as far as registers go, load and start the firmware itself (the non-secure DDK flow), without GPUEB. The
  remaining unknown is the EMI/GPU MPU protection of the firmware's memory (`IPI_ID_GPUMPU` on stock).
- `rgx.fw` FW-info block (last 4 KiB, `scratchpad/gpu/tools/rgxfw.py`): BVNC 35.3.408.101; META_CODE at FW VA
  0x40000000 (alloc 0xac80), META_PRIVATE_DATA 0x38880000 (0x45a0), COREMEM_CODE 0x80005680 (0x12980),
  COREMEM_DATA 0x82002000 (0x2000).

Next concrete step: port `rgxfwimageutils.c` (layout + LDR processing) and the volcanic `rgxstartstop.c` META boot
(slave-port writes of the boot config, `META_CR_TXENABLE`), with the firmware heap mapped by a minimal MMU v4 page
table; success = the firmware's trace buffer / `RGXFWIF_SYSDATA` health counter moving.

## 7. Step 3 progress (25 Nov 2026, second session; boot-arg now `mp_pvr=N`, image `boot-pvr12.img` = `mp_pvr=4`)

`mp_pvr` became one number (the boot-args line hit XNU's 607-character limit): 1 = power + ID with VGPU as LK
left it, 2 = + enable VGPU, 3 = + clock, 4 = + GPU MMU / META DMA test. `mp_pvr_off=1` powers down at the end.

**Clock/voltage.** The vendor OPP table (`gpufreq_mt6855.h g_default_gpu`, 37 entries, 950 MHz @ 0.80 V down to
**390 MHz @ 0.625 V**, VSRAM 0.75 V below 900 MHz) puts LK's 480 MHz at 0.6375 V, so 480 MHz at 0.60 V is out.
The driver now: reads VSRAM (MT6369 VSRAM_CORE VOSEL 0x1b3e = 0x38 → 0.75 V, OK, only read), writes VGPU VOSEL
(MT6363 0x251) to 0x64 = 0.625 V and programs MFGPLL to 390 MHz (CON1 = 1<<31 | 2<<24 | 0xf0000). **The VOSEL
write does not stick** (SPMI write completes, reads back 0x60; `evidence/usblink-20261125T015311Z-pvr3.log`):
the AP cannot change VBUCK5's voltage through 0x251 (enable through 0x240 works). Likely the buck's voltage is
owned by another SPMI master (GPUEB's) or needs a key; open question. Fallback used: **200 MHz** (posdiv /16,
PCW 0x1ec4ec) at LK's 0.60 V — half the lowest OPP's frequency, 25 mV under it.
`PVR: clock: VGPU VOSEL 0x60 (600000 uV), VSRAM 750000 uV, MFGPLL 199999 kHz (CON0 ff03f47d CON1 841ec4ec ...)`

**More power-on steps found** (after MFG1, all in `mfgTopInit`):
- MFG_TOP HW DCM and transaction-merger values of `gpufreq_mt6855.c` (merger now *off*, 0x1818f780).
- `gpu_set_rgx_bus_secure()` from the stock gpueb.ko is **SMC 0xc2000530 with x1 = 1**; called from XNU it returns
  0 and ATF clears `RGX_CR_SYS_BUS_SECURE` (1 → 0). So the TrustZone side cooperates.
- **MFG_RPC sleep protection** (`MFG_GPU_EB_SPM_RPC_SLP_PROT`, 0x13f91040 enable = 0x000f000f after LK, status
  0x13f91048): with it set, the GPU MMU's first page-catalogue fetch never returns (`RGX_CR_MMU_STATUS` PC_READS =
  1, META slave-port memory reads time out). Writing 0x000f000f to 0x13f91044 clears it (status 0xffffffff →
  0xfffafffa). The stock AP-side code never does this; GPUEB's firmware must.

**GPU memory test** (`fwDmaTest`, the DDK's RGXFabricCoherencyTest idea): one MMU v4 context (PC/PD/PT built per
`rgxmmudefs_km.h`, FW heap VA 0xe1c0000000 = META bootloader segment 6 at META 0x40000000), CBASE contexts 0 and 7,
the DDK's volcanic reset sequence, META out of reset, slave-port accesses (unpacked registers 0x3000..0x30c0).
- **GPU reads of our RAM work**: `PVR: fw: GPU read of our RAM (META c0000000 -> 103180000): read c0ffee01`.
- **GPU writes do not reach DRAM.** With the bootloader segment's default (SLC cached, 0x003000e1) META reads its
  own write back (`600df00d`) but DRAM keeps 0; with the DDK's uncached FWIF policy (0x000071e1) even META reads 0.
  Writing 256 KiB (one word per 128-byte line, twice the SLC) evicts lines, yet **0 of 2048 lines land in DRAM**
  (`evidence/usblink-20261125T063330Z-pvr12.log`). No MMU fault is reported.
- So a write path between the GPU and EMI is still closed. Candidates, in order: (1) the MFG_RPC protection bits
  still showing in its status (1, 3, 17, 19 = 0xfffafffa after the clear: probably the write channels, which may
  need a different clear/handshake GPUEB does); (2) the EMI MPU (domain permissions for the GPU master; the DDK's
  secure build uses EMI MPU region 28 for the FW: `sysconfig.c mfg_set_emi_mpu`); (3) a write-side GALS/async
  setting in MFG_TOP. Next experiments: dump MFG_RPC 0x13f91000-0x13f911ff and the EMI MPU violation registers
  after a failed write; disassemble the GPUEB firmware (RISC-V, LK loads it at 0x13c40000; the image is the `gpueb`
  partition of the stock firmware) for its CMD_POWER_CONTROL sequence, which is the authoritative list of what
  "power on" means on this SoC; or ask GPUEB itself to power on (IPI_ID_GPUFREQ CMD_POWER_CONTROL) and compare
  register state.

Firmware boot itself (LDR processing, boot config, coremem, SYSINIT) is not started: it needs working GPU writes.
`tools/rgxfw.py` (scratchpad) now walks the LDR: CONFIG writes (META TXCATCH/caches), data at 0x38880000 (META
global alias 0xb8880000), bootloader stub at 0x40000000 (0x74 bytes), code 0x40001000..0x4000a400, coremem code
0x80005680..0x80014700, coremem data 0x82000000..0x82003000, final CONFIG + START_THREADS. FW heap
(RGX_FW_HEAP_SHIFT 26): 64 MiB at 0xe1c0000000, config heap (CONNECTION_CTL, OSINIT, SYSINIT at 64 KiB steps)
at 0xe1c3fd0000.

Also tried, no change (writes still lost): transaction merger off; PTEs with the CC (coherent) bit
(`boot-pvr13.img`). Register state after a failed write (`scratchpad/gpu/pvr12-regs.txt`): MFG_RPC 0x13f90000 =
08010030 012b0000 00000000 0fc00100, 0x13f90010 = ffffffff, 0x13f91060 = 10000024 1000005b, 0x13f91070 =
c0000312, 0x13f91090 = ffff0000, slp-prot status 0x13f91048 = fffafffa; MFG_TOP 0x8b4 = ffffffff (next to the
write merger), 0x0e4 = deadbeaf. Without MediaTek register documentation these need the GPUEB firmware's power-on
code to interpret; that disassembly is the next step.

### 7a. Offline analysis of GPUEB (25 Nov 2026, third session, no phone) and the test images

**GPUEB firmware.** The stock `gpueb` partition (fetched alone from the stock zip by HTTP range,
`scratchpad/gpu/eb/gpueb.img`, tool `gpu/tools/zipget.py`) holds two MTK images: `tinysys-gpueb-RV33_A` (FreeRTOS
on RISC-V; a plain 0x1d66c-byte segment loaded at GPUEB address 0 = AP 0x13c40000, plus an encrypted 0x4b250-byte
segment) and `gpufw` (the secure build's META firmware, 193 KiB, same DDK 1.15 strings as `rgx.fw`). The plain
segment has all the gpufreq code; `gpu/tools/rvann.py` annotates `llvm-objdump` output with constants and strings
(`gpu/eb/seg0.ann`). Peripheral addresses are the AP's (0x13f9xxxx etc.); a few MediaTek custom instructions
(opcode 0x67 with funct3 != 0 = compare-and-branch; `0x08x5x533` = extract bit rs2) do not decode but are clear
from context.

**What `__gpufreq_power_control(ON)` does on GPUEB** (0x8fc8.., footprint steps 1..9): buck on (VGPU through
GPUEB's *own* PMIF channel; descriptor at 0x14ff4: VOSEL 0x251, EN 0x240 bit 5, 6250 uV) -> AOC -> MTCMOS ->
clock -> HWAPM (MFG_TOP 0xc10..0xc34, 0xc00 = 0x9004001b then 0x8004001b) -> HW DCM -> merger *light*
(0x1818f783) -> `RGX_CR_SYS_BUS_SECURE = 0` (a plain write, no SMC). The MTCMOS step (`__gpufreq_rpc_control`,
0xb324) is the one that differs from what we do: **MFG1 is switched through MFG_RPC 0x13f91070**, not SPM 0xebc
(same bit layout: ON, wait bit 30, ON_2ND, wait 31:30, clear CLK_DIS, clear ISO, set RST_B, clear SRAM_PDN, wait
bit 12 = 0), then INFRACFG_AO 0xc68 = 0xc0000 (EMISYS0 only; GPUEB never touches the MD0 bits 0-3), then
MFG_RPC 0x1044 = 0xf0000 *followed by* 0x1044 = 0xf (no status wait). Power-off is the mirror: 0x1040 = 0xf, wait
0x1048 & 0xf = 0xf, 0x1040 = 0xf0000, wait, EMISYS0 set + ack (0xc6c), then 0x1070 down. On a timeout GPUEB dumps
0x13f91070 / SPM 0xebc, 0x13f91048 / IFR 0xc6c, NTH_EMICFG 0x1021c82c/830 (MFG EMI0/1 GALS slave debug) and
0x10270228/22c (M6M7 idle bits): the vendor's own list of what can block the GPU's bus.

**Most likely cause of the lost writes** (about 60 %): the GPU's write channels are still held by the MFG sleep
protection, because MFG1 was brought up only from the SPM side. After our power-on MFG_RPC's own MFG1 register reads
`c0000312` (acks set, but ISO, CLK_DIS, SRAM_PDN asserted and RST_B low from MFG_RPC's side) and the slp-prot status
stays `fffafffa`: ports 1 and 3 (and 17, 19) never complete the release handshake, 0 and 2 do. Reads work and
writes vanish without an MMU fault or a bus error, which fits "read ports released, write ports not". The EMI MPU is
less likely (about 15 %: non-secure DRAM outside the secure ranges is open to all domains by default, and region 28 is
only the secure build's FW region, `sysconfig.c mfg_set_emi_mpu`); the GPU-side AXI/ACE setup already matches the
DDK's `RGXInitAXIACE` (no HMMU on this core); a GPUMPU (`IPI_ID_GPUMPU`, `CMD_INIT_PAGE_TABLE`) exists in the stock
driver, but devonn's DT has no `MEM_ID_MPU`, so it is not in use.

**VGPU voltage** (about 65 %): the **SPMI PMIF MPU** (stock DT `spmi_pmif_mpu@1c804900`, driver `spmi-mtk-mpu.ko`):
it filters PMIC writes per PMIF channel; `0x9b0` = PMIC_ALL_RGN_EN (stock ORs in 0x60401 then writes 1 to `0x900`,
which looks like a lock; DT property `disable` makes it write 0, "Disable PMIF MPU"). GPUEB owns VGPU through its own
PMIF channel, so a region protecting MT6363 0x251 against the AP channel explains why VOSEL writes are dropped while
the EN write lands. Linux's mt6363 driver writes 0x251 without any key (the buck key 0x142a = 0x5543 is only for
mode changes).

**GPUEB mailbox protocol** (stock DT + `gpueb_ipi.c`, `gpufreq_v2.c`, `gpufreq_ipi.h`): one mbox of 0xa0 4-byte
slots at 0x13c5fd80; send pins in `send_table` order (id, mbox, slots) then receive pins, so IPI_ID_GPUFREQ (pin 1)
sends in slots 4..11 and receives in slots 54..61. Send: write the slots, `1 << pin` to 0x13c62004; 0x13c62000 shows
it pending. Reply: 0x13c62078 bit set, read the slots, write the bit to 0x13c62074. Message = `struct
gpufreq_ipi_data` (8 words: cmd, target, union). Stock order: `CMD_INIT_SHARED_MEM` (status_base u64, debug_base
u64, status_size >= 0x158, debug_size; GPUEB maps the address itself) then `CMD_POWER_CONTROL` (u.power_state = 1).

**Implemented** (PVRGPU.cpp; `PVRGPU.h` gives the km port `pvrgpu_get_info` / `pvrgpu_set_power`):
- `mp_pvr=5` (`boot-pvr14.img`): power-on as before, then the DRAM-write ladder, cumulative, a fresh GPU reset and
  the full write test (word, 128-byte burst, 2048-line SLC eviction) after each step, stopping at the first PASS:
  0 as is; 1 slp-prot set/release again with GPUEB's handshake and order; 2 MFG1 through MFG_RPC 0x1070 + EMISYS0 +
  release; 3 HWAPM + merger light; 4 ACE_CTRL reset value; 5 ACE_CTRL 0. Then `PVR: RESULT:` and a `PVR: diag` dump
  (RPC/IFR status, NTH_EMICFG, EMI MPU 0x102261f0/1f8/1fc, MIU MPU, MIU KP, RGX SOC_AXI).
- `mp_pvr=6` (`boot-pvr15.img`): MFG1 powered through MFG_RPC from the start (fallback SPM), slp-prot released in
  GPUEB order, then the same ladder.
- `mp_pvr=7` (`boot-pvr16.img`): GPUEB does the power-on by IPI; then ID read, the write test, the diag dump, and the
  ladder if it failed. If GPUEB does not answer, it falls back to `mp_pvr=6`.
- In all of them (level >= 3) a dropped VOSEL write is retried after writing PMIF MPU RGN_EN = 0, logged with the MPU
  registers.

Test procedure: `scratchpad/gpu/pvr14-procedure.txt`.

### 7b. On-phone results, 29 Nov 2026 (`boot-pvr14..23`)

- **VGPU fixed**: the SPMI PMIF MPU was the lock. Writing 0 to PMIC_ALL_RGN_EN (0x1c8049b0) makes the VOSEL write
  stick ("VGPU VOSEL with the PMIF MPU off: ... STICKS"). The register was not locked.
- **GPUEB mailbox works** (`mp_pvr>=7`): CMD_INIT_SHARED_MEM and CMD_POWER_CONTROL answer in 10-200 us;
  CMD_GET_FREQ_BY_IDX(0/36) = 950000/390000 kHz; CMD_FIX_TARGET_OPPIDX(36) sets MFGPLL to 390 MHz, and GPUEB picks
  VGPU 0x5c = 0.575 V for it (binned). GPUEB's writes to *our* shared memory are blocked by the **MIU MPU**
  (0x10352000; write set 0x1c0..: 1c4/1c8/1cc = EMI address = PA - 0x40000000 in 39:32 / 31:16 / 15:0, err 1, AXI id
  0x2b7 port 7 = GPUEB; also flagged in EMI CEN 0x10219000 1f0 (id) / 1f8 (address) / 1fc bit 21), so the shared
  status stays 0. GPUEB may only write its LK-reserved memory.
- **GPU writes still lost** after every step: our SPM or MFG_RPC power-on, GPUEB's own power-on, sleep-protection
  handshakes, HWAPM, merger, ACE_CTRL variants (DDK value, reset value, 0, NONSECURE_PROT_MATCH), PTE AXCACHE
  (dev-nonbuf, dev-buf, normal-nonbuf, WBRWALLOC, with and without CC), SLC bypass, and a 2 MiB eviction pass
  (the SLC is **512 KiB**, SLC_STATUS2[63:48]; the earlier 256 KiB pass could not evict). Seven pages in different
  DRAM ranges plus one in the kernel image: nothing lands. RGX_CR_SLC_STATUS1 = 0 (no outstanding writes: they are
  acknowledged), no MMU fault, no MIU/EMI MPU violation for the GPU, MFG_RPC slp-prot status `fffafffa` even after
  GPUEB's power-on (its normal state). MFG2 does not power on by SPM alone (no ack). SMC 0xc2000530 with x1 = 0
  panics the AP (never again).
- So the writes are accepted and discarded somewhere between the SLC and DRAM, without any MPU logging the GPU.
  `boot-pvr23` (`mp_pvr=12`) searches all of XNU's pages for a GPU-written signature (are writes redirected?) and dumps
  the NTH EMI MPU (0x10351000), FMEM/INFRA bus debug and the MFG blocks GPUEB maps for fast DVFS (0x13fbb000,
  0x13fde000).
- Separate from this: the km's META fault (pvrkm4, "PC = 7, Cat Base Reg") is a CBASE setup mismatch. The stock
  firmware is the trusted-device build, which uses FW MMU context 7 for FWIF data, and the non-TD km never programs
  context 7 (KM-PORT.md §0).
- Session levels now (`mp_pvr`, run from a thread 25-40 s after boot so the USB log shows a crash): 8 = GPUEB
  power-on + DVFS + MPU decode + address sweep + AXCACHE ladder; 9 = MFG/EMI register windows; 10 = SLC bypass + 2 MiB
  eviction; 11 = MFG2; 12 = NTH EMI MPU / bus debug windows + signature search.

**State at the pause (29 Nov 2026, user: GPU work stops until native cellular is done).** The tree builds:
`boot-pvr23.img` was built from the current PVRGPU.cpp, and only docs changed after that. `boot-pvr23` (`mp_pvr=12
mp_pvr_delay=25000`) was **never run**: its queued phone run was cancelled at the pause. Default boots are unaffected
(`mp_pvr` off). Evidence: `evidence/usblink-20261129T*-pvr1[4-9].log`, `-pvr2[0-2].log`.
Next step, in order:
1. Run `scratchpad/devonn-test.sh pvr23 90` and `grep -a -E 'PVR: (bypass|alias|cfg|session)'`. If the signature
   turns up at another address, the write address is being changed (look at the bit pattern); if not, compare
   the NTH EMI MPU window before and after the write.
2. If writes are discarded and nobody logs them, the remaining leads:
   - GPU bus security/domain attributes set outside GPUEB's power-on. The stock path is the trusted-device one: the
     km sends the FW to GPUEB (IPI_ID_SECURE_GPU), and GPUEB loads and starts META from its LK-reserved secure memory.
     Try that path with the mailbox, which works now, and run the write test after GPUEB starts the FW.
   - MFG_TOP registers with unknown meaning (0x8b4 = ffffffff, 0x8e0/0x8e4, 0x0e4 = deadbeaf) and the AXI
     width/strobe conversion: writes acknowledged without changing memory look like zero byte strobes.
   - Booting stock Android and reading MFG_TOP/MFG_RPC/EMI registers there (needs root or a debug path) would give
     the reference register state.
3. km helper: program FW MMU context 7 (KM-PORT.md §0) before expecting the firmware to boot.

**30 Nov 2026, offline: why the km's firmware can write and PVRGPU's test cannot.** The km's run pvrkm5 used the
same SoC power-on (PVRGPU `mp_pvr=3`) and its firmware's writes reached the CPU, so the SoC side (VGPU, MTCMOS,
sleep protection, EMI/MIU MPU, SLC, AXI) is not what drops writes. The km's host-side start writes no SLC, AXI or
clock register that PVRGPU does not. The km's later dump shows CLK_CTRL0 at the reset value 0x2A80020000020200,
the same as ours, and SOC_AXI 0xc; only SPU_ENABLE differs (1 while the firmware runs). Its CBASE contexts 0 and 7
match ours. What differs is **who issues the write**:
- In the DDK, firmware data is written by the CPU and by code running on META.
- PVRGPU wrote only through the **META slave port** (`MSLVCTRL0`/`MSLVDATAT`: host debug access into META's address
  space).
- No vendor flow writes DRAM through the slave port. The DDK's `RGXFabricCoherencyTest` skips its GPU-write/CPU-read
  half on non-snooping systems (`eCacheSnoopingMode = SNOOP_NONE` on MT6855). In the stock flow the CPU, or GPUEB
  through the LDR stream, places the firmware, and META runs it.
- Slave-port *reads* work, and slave-port writes are visible to later slave-port reads through the SLC, but no
  slave-port write ever left the GPU: not with the SLC-bypass policy, not after 2 MiB of evictions.

Conclusion (likely, to be confirmed on the phone): **the test path was the problem, not the GPU's DRAM writes.**
Slave-port memory writes do not reach the fabric on this core/SoC, while META's own stores do.

Test image `boot-pvr24.img` (`mp_pvr=13`; the session starts 40 s after boot, because with other helpers' arguments the boot-args line no longer has room for `mp_pvr_delay`): after GPUEB's power-on and the usual setup, META runs
a 6-instruction core-mode program (hand-encoded from binutils 2.30 `include/opcode/metag.h`):
`MOVT A0.3,#0x5a5a; ADD A0.3,A0.3,#0x7e57; MOVT A0.2,#0xc000; ADD A0.2,A0.2,#0x300; SETD [A0.2],A0.3; B .`.
It sits at META 0xc0000400, segment 6 uses the SLC-bypass policy, and the thread is started as
`RGXStartFirmware` does. The control is a slave-port write to +0x304.
Procedure: `scratchpad/devonn-test.sh pvr24 80`, then `grep -a -E 'PVR: (meta-core|RESULT|test 13|session)'`.
- "META core stores reach DRAM, slave-port writes do not" confirms the conclusion. The DRAM-write blocker is then
  gone; the km work goes on (its open items are cache-mode visibility and interrupts, KM-PORT.md §0).
- "PC while running ... (want c0000414)" shows whether the program ran. If it did not run, the hand encoding needs
  checking: for example, run the stock `rgx.fw` bootloader instead, or have the km boot the firmware and compare.
