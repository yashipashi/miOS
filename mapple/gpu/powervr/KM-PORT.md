# pvrsrvkm (DDK 1.15@6133110) on XNU: port status

## Power-transition latency, 6 December 2026

Stackshots showed frame submissions blocked in `gpueb_exchange_init` while holding the DDK power lock. This transport was sleeping 10 ms between checks even for the firmware's short power-on/off replies. It now polls briefly, then sleeps 1 ms, preserving the original absolute timeout, receive-bit validation and factory 3 ms active power management. Routine successful power transitions no longer emit synchronous log lines.

With the same frontend and ICD, 1,194 measured full-resolution textured CoreAnimation frames improved from 19.91 to 85.73 frames/s; p95 fell from 59,226 to 12,683 microseconds. All 2,592,000 final pixels matched. Native surface producer-fence exclusion and completion also pass on the final kernel. The loader/firmware replay tests pass. [Controlled measurements](../../../evidence/devonn-gpu-power-poll-20261206.log).

The corrected kernel is installed with the original cellular command line and no automatic system Metal publication. System trials still show completion outliers near lock-screen transitions, so interactive performance and the earlier device-loss fault remain unqualified. The guardian measures new command windows rather than repeatedly counting an idle snapshot; its hands-on mode retains failure/latency recovery while waiting for interaction. See [current deployment and reproduction details](metal/README.md).

## Native Metal frontend, 5 December 2026

**Deployment rolled back:** the owner reported a severe UI slowdown. Later logs record a backboardd 2D-engine lockup, page-catalog fault and device loss. The previous working cellular boot image was restored and the system Metal plugin disabled at that rollback. The 6 December work above records the newer kernel and controlled trials. The short correctness tests below did not establish interactive performance or sustained reliability. [Regression evidence](../../../evidence/devonn-system-metal-regression-20261205.log).

System Metal discovery now selects the physical PowerVR device through an IOAcceleratorES plugin. The handset's backboardd compositor has completed hundreds of GPU command buffers and thousands of draws with no frontend refusal in the observed run. The independent public-API consumer checks the actual accelerator-to-PVRGPU registry chain and hardware BVNC, compute results, writable and read-only no-copy memory, mipmaps, clear and patterned rendering. Separate handset checks cover IOSurface imports, padding, BGRA storage writes, CoreImage, CARenderer and native producer-fence waits. [Build, provenance, reproduction and limits](metal/README.md) · [Filtered hardware evidence](../../../evidence/devonn-system-metal-20261205.log).

The kernel retains IOSurfaces and ordinary user pages through authenticated dma-buf fds. Read-only imports keep their permission limit in the PMR and GPU mappings. Explicit kernel cache ownership operations fix repeated CPU updates of imported pages. Surface promises are visible before commit returns and capture real submitted hardware fences before scheduled callbacks. A guarded trial restores software discovery if a frontend call refuses the compositor's work.

The frontend withholds Apple3 capability because its required extended-range blending is not implemented. Runtime pipeline caches stay in memory after a saved OEM cache crashed on cross-process reload. Successful checks may still emit the OEM virtual-descriptor leak warning seen in the older renderer. Cellular boot arguments are preserved; 5G work remains paused. `~/open-mapple` stays read-only.

## Devonn firmware driver, 1 December 2026

The physical devonn handset completed GPU rendering on the PowerVR BXM-8-256. A shader triangle matched all 2,048 expected RGBA pixels. An independent compiled Metal compute kernel produced all 257 expected words on each of two dispatches through the app’s renderer. The transfer engine copied 4,096 words and preserved all 4,096 source words. Two separate GPU clears filled a CPU-visible IOSurface with the expected 1,952 pixels each and preserved its row padding. A second transfer test verified two fills across all 4,096 words. [Filtered handset evidence](../../../evidence/devonn-gpueb-20261201.log) · [Mobile UIKit test and private packaging](app/README.md).

On the Moto, the bootloader provided a 2 MiB GPUEB shared reservation. Its device and reservation nodes agreed on the range. Motorola's secure GPU firmware accepted its named 200 KiB IPC slice and returned a separate 3,989,504-byte firmware allocation. In a second cold boot, the GPUFREQ firmware populated its assigned status buffer with 37 operating points, 480,000 kHz, power control enabled and zero active power references. The reported frequency at zero power references is a configuration value. The readback measurements below use submissions made after the GPU powered on.

With the trusted DDK enabled, GPUFREQ raised the power count to one at 480 MHz. The driver read BVNC 35.3.408.101 from the GPU, registered its render and sync devices, and released that power reference. The factory firmware has an 8,192-byte core data allocation at offset 17,920 in its PMR. After the driver handled that measured offset, the secure coprocessor accepted the image upload, power configuration, start and stop. A fresh process opened the render device successfully. The suballocation replay covers offsets inside a PMR and rejects a gap or a byte outside the firmware grant. The [filtered hardware log](../../../evidence/devonn-gpueb-20261201.log) records the observed stages.

The current boot options select the following driver behavior. Set `mp_pvr=0` for all three.

| Boot option | Driver operation |
| --- | --- |
| `mp_gpueb=1 mp_pvrkm=0` | Register the named staging slice with the secure GPU firmware and validate its allocation reply. |
| `mp_gpueb=2 mp_pvrkm=0` | Also register GPUFREQ status and debug buffers using the vendor's 1 KiB / 3 KiB split. |
| `mp_gpueb=3 mp_pvrkm=1` | Request GPU power through GPUFREQ, publish the PowerVR driver after a confirmed power reference, and route the DDK's firmware and power callbacks through the trusted coprocessor. Opening the render device invokes normal DDK initialization. |

The production driver uses the factory RGX firmware and shader hashes. GPUEB owns the protected firmware allocation, and the host writes only the vendor-designated staging region. Protected PMR and client address checks use the DDK's standard policy. The loader's normal devonn build includes the LK resource handoff. The loader replay runs with `python3 mapple/gpu/powervr/test-gpueb.py`, a C/C++ compiler and the device-tree utilities.

At the 1 December milestone, public `MTLCreateSystemDefaultDevice()` returned no device on the cellular baseline and handset renders used an app-owned graphics driver. The 5 December integration above adds system discovery and the compositor. The independent public Metal/IOSurface test in `metal-surface-check.m` and the Vulkan shader in `vulkan-pixel-check.c` also passed on an Apple M2.

### Verified Motorola graphics userspace

The G54 factory release `V1TDS35H.83-20-5-6` contains an updated MT6855 allocator for the same BVNC 35.3.408.101 and DDK 1.15@6133110. The Moto's signed slot-A boot metadata and the G54 signed metadata use the same OEM AVB public key, SHA256 `c2224571c9cd5c89200a7311b1e37aa9cf751e2e19753e8d3702bca00be1d42c`. AOSP avbtool verified the G54 vendor partition and its stored SHA256 tree against the signed root `4c66d311be874c9c5711d72e9b3d91f22da5b0132c345c9a0db9b2bc2970d081`. The vendor kernel module came from the separately verified `vendor_dlkm` root `4dc6b7ed92140de0eeeb67674e999adbfa357c198ce0f64b3f93f00c67ca5975` and was examined only for its version and heap ABI. The devonn and G54 shader images have identical hashes. The phone continues to boot its own factory firmware.

`prepare-oem-userspace.py` verifies both signatures, the shared OEM key, the complete vendor data and hash tree, and the individual digests before materializing the seven OEM graphics libraries. It requires the official AOSP `avbtool.py`, `dump.erofs`, and the complete unmodified vendor image. The output must be a new directory. The private test process searches these libraries first and uses the existing Android system dependencies. On the physical devonn, this process enumerated a PowerVR BXM-8-256 and created a Vulkan logical device after the native GPU sync implementation was connected. The vendor driver submitted two transfer commands successfully. The firmware consumed all eight host commands, and the host sampled all six firmware interrupts. Firmware recorded a 2D engine lockup and recovered it. On that earlier boot the two fills matched 0 of 4,096 words and the separate shader matched 0 of 2,048 pixels. On the factory-timing build all three engines completed verified work. See [the filtered hardware log](../../../evidence/devonn-gpueb-20261201.log).

The original devonn services library selected the General heap for a protected parameter allocation, which the kernel rejected. The tested mixed configuration retains devonn’s Vulkan HAL, shader compiler and supporting libraries, with the verified G54 `libsrv_um.so` selecting the permitted heap. Both OEM service libraries export the same 310 dynamic symbols. The signed G54 and devonn `rgx.sh` shader images are byte-identical. Their 118,784-byte firmware images differ. The devonn continues to use its original firmware. The `pvr-firmware-log.c` diagnostic calls the normal OEM service API. Mode `on` records MAIN/HWR events, `power` adds the vendor's PM/POW event groups, `dump` requests the driver's current firmware log and `off` ends recording. Decode a USB capture using `python3 mapple/gpu/powervr/decode-firmware-trace.py /path/to/capture.log`. The decoder preserves row offsets when serial output has truncated words.

The compiled XNU and shipped devonn kernels have identical numeric data across all 37 BVNC feature and errata arrays and all 91 numeric AppHint defaults. The original board layer specifies 480 MHz, active power management, firmware-managed internal power islands and 3 ms of idle latency. The earlier XNU board layer disabled internal power islands and selected 100 ms. Its first compute-only workload reached firmware, stalled at phase zero and triggered recovery. Firmware attributed all 48 USC slots to the geometry engine even though no geometry job had run on that boot. The XNU board settings now match the original devonn timing descriptor. On hardware the firmware confirmed configuration `0x20020010` and 3 ms, then the same workloads passed their independent readbacks. The source definitions are in Motorola’s [MT6855 timing header](https://github.com/MotorolaMobilityLLC/vendor-mediatek-kernel_modules-gpu/blob/MMI-U1TOS34.1-157-5-13/gpu_rgx/m1.15RTM26133109/services/system/volcanic/rgx_mtk/mt6855/mtk_mfgsys.h) and [platform configuration](https://github.com/MotorolaMobilityLLC/vendor-mediatek-kernel_modules-gpu/blob/MMI-U1TOS34.1-157-5-13/gpu_rgx/m1.15RTM26133109/services/system/volcanic/rgx_mtk/sysconfig.c).

```sh
python3 prepare-oem-userspace.py --avbtool /path/to/avbtool.py \
  --devonn-vbmeta /path/to/devonn/vbmeta_a.img --donor-vbmeta /path/to/cancunf/vbmeta.img \
  --vendor /path/to/cancunf/vendor.img /path/to/new-gpu-root
```

Motorola publishes the [GPUEB memory layout](https://github.com/MotorolaMobilityLLC/kernel-mtk/blob/2316d902e6c6b0502a4755e0f0af045d857bedb9/drivers/gpu/mediatek/gpueb/gpueb_reserved_mem.c), [GPUFREQ initialization](https://github.com/MotorolaMobilityLLC/kernel-mtk/blob/2316d902e6c6b0502a4755e0f0af045d857bedb9/drivers/gpu/mediatek/gpufreq/v2/gpufreq_v2.c), and [MT6855 trusted-device callbacks](https://github.com/MotorolaMobilityLLC/vendor-mediatek-kernel_modules-gpu/blob/MMI-U1TOS34.1-157-5-13/gpu_rgx/m1.15RTM26133109/services/system/volcanic/rgx_mtk/mt6855/mtk_mfgsys.c).

## 0. Phone milestones (29 Nov 2026)

- **pvrkm3** (`mp_pvr=3 mp_pvrkm=2`, connect-only), `evidence/usblink-20261129T130225Z-pvrkm3.log`: the km comes up on
  the phone (`services 1.15@6133110 up`, BVNC 35.3.408.101 read, `/dev/dri/renderD128` and `/dev/pvr_sync` made).
  The stock Vulkan driver through android-compat's `xnu` backend on iOS: **vkCreateInstance OK** (SRVCORE CONNECT
  through the real km), vkEnumeratePhysicalDevices = 1, **'PowerVR BXM-8-256'**, Vulkan 1.1.170, driver 0x5d9576
  (6133110), vendor 0x1010, 1 heap (2559 MiB), 3 memory types (0x1, 0x7, 0xb), queue family 0 flags 0x7 × 2.
- Host (`hwvk_probe_km`: the same stock userland with the km linked in, `ACOMPAT_DEVICE=km`) reaches vkCreateDevice;
  it fails (-3) where the km must send its first firmware command (RGXCreateFreeList2 → FW wait). **vkCreateDevice
  needs the firmware**, so it waits for the DRAM-write fix.

- **pvrkm4** (`mp_pvr=3 mp_pvrkm=3`, init without firmware), `evidence/usblink-20261129T172437Z-pvrkm4.log`:
  RGXInit on the phone works (rgx.fw/rgx.sh read from `/usr/share/firmware/pvr/`, FW heaps/MMU set up,
  RGX_CR_SOC_AXI 0xc), vkCreateInstance/properties as above, vkCreateDevice runs to RGXCreateFreeList2, whose
  firmware command powers the GPU on and **boots META with the km's own sequence**. Result after the 5 s wait:
  - `RGXCheckFWBootStage: FW reached boot stage 4/6` = FW_BOOT_MAIN_STARTED (bootloader, caches, META TLB done;
    the firmware's main ran), T0 PC 0x40002D3C, SP 0x82000038 (coremem);
  - then **META MMU fault**: `MMU_FAULT_STATUS_META 0xE00700E1C3FF0009`: context 7 (FW), read of 0xE1C3FF0000
    (RGXFWIF_SYSINIT, the FW config sub-heap at a fixed address), level **Cat Base Reg**; core MMU OK.
  - So GPU reads through the FW MMU context work far enough to load and start the firmware; the next blocker is
    this context-7 fault at the SYSINIT read (before any FW write to DRAM matters). vkCreateDevice returns -3.
- **Cause of the context-7 fault (km side, fixed):** the stock rgx.fw is a *trusted-device* firmware build; it
  reads Host/FW data (SYSINIT, CCBs, ...) through FW MMU context 7 (`MMU_CONTEXT_MAPPING_FWIF` 7 with
  SUPPORT_TRUSTED_DEVICE). The non-TD km sets FWIF = FWPRIV = 0, so `RGXInitBIF` never programmed CBASE 7 and the
  km's META segment MMU data segments pointed at context 0. Patched `rgxdefs_km.h` (+ `rgxdebug.c`) to the TD
  values for `PVR_XNU`. Nothing else about the TD build is needed for the boot.
- **pvrkm5** (same + context 7), `evidence/usblink-20261129T220408Z-pvrkm5.log`: **the firmware boots** — RGX power
  state ON, "FW info: 1.15 @ 6133110", MMU (Core) OK, MMU (Meta) OK, FW OS 0 state *active*, FW power IDLE,
  "Kernel CCB commands executed = 4", FW IRQ count 5. So with the km's start sequence the firmware's writes to
  FW memory **are visible to the CPU** (bFirmwareStarted, sysdata counters) — note for the DRAM-write work in
  PLAN.md §7. Remaining failures: `RGXWaitForKCCBSlotUpdate` timeout (kCCB RO stays 0 from the CPU's view while
  4 commands executed), and "LISR has not received the last 3 interrupts" (LISR sampled 2 of 5) → FW state
  "NOT RESPONDING - Missing interrupts". Next: interrupt delivery (counters added in PVRKM.cpp, shown in the
  dump's System line) and the visibility of the kCCB control/return-slot writes.
- **pvrkm6** (IRQ counters in the dump's "System: GPU interrupt" line), `evidence/usblink-20261129T221250Z-pvrkm6.log`:
  the log has no PVR/PVRKM lines at all (nor the launchd boot-args line), so nothing was learnt; rerun it.
- **State at the pause (29 Nov 2026, GPU work paused for native cellular):**
  - Fixed and on the phone: FW MMU context 7 (TD firmware) → firmware boots (pvrkm5).
  - Fixed, built and tested on the host only, not in a kernel image yet: `physmem_osmem_xnu.c` now uses the
    *effective* CPU cache mode (`DevmemCPUCacheMode`), e.g. CPU_CACHE_COHERENT on this non-snooping SoC →
    write-combined. Before, FW-written data in OS-page PMRs had cached kernel mappings, a likely cause of the
    stale kCCB read offset / return slot (`RGXWaitForKCCBSlotUpdate` timeout) seen in pvrkm5.
  - Open: missing interrupts (FW IRQ count 5, LISR sampled 2).
  - **Next step:** build `mp_pvr=3 mp_pvrkm=3` with the current tree, run the probe, and read (a) whether the
    kCCB RO / slot timeout is gone, (b) the "System: GPU interrupt: N handler calls, M claimed" line. If calls stay
    0, check the GIC routing of SPI 0x10d (ADT `rgx` interrupts, MappleGIC) and any MFG-side interrupt enable.
    Then `mp_pvrkm=1`.
  - Not done: the device-caps dump for metal2vulkan. `tools/gen_caps.py` → `tools/pvr_caps_gen.h` (printers for
    Features2/Properties2 and the 1.1/extension structs, generated from vulkan_core.h) exist; still to write:
    `tools/pvr_caps.c` calling them after vkEnumeratePhysicalDevices, wiring it into hwvk_probe, and saving
    `mapple/gpu/android-compat/pvr-device-caps.txt`. This needs no firmware (mp_pvrkm=2 is enough).
  - Builds as left: host harness (ALL CHECKS PASSED), android-compat host + `hwvk_probe_km` + `IOS=1`. Last kernel
    image `boot-pvrkm6.img`, built from the tree minus the physmem_osmem_xnu.c change.
- **Offline work, 30 Nov 2026 (phone unavailable):**
  - **Image ready: `boot-pvrkm7.img`** (`mp_pvr=3 mp_pvrkm=3`), the full current tree: FW context 7, the
    effective-cache-mode fix in the OS PMR factory, the interrupt counters.
  - **Device caps: `mapple/gpu/android-compat/pvr-device-caps.txt`** (398 lines: 66 device extensions with
    versions, all limits, Features/Features2, core-1.1 and extension structs). Produced on the host by
    `hwvk_probe_km` (stock userland + km, connect-only): the driver derives them from the BVNC through the km, not
    from live hardware, so the phone should match; confirm with `HWVK_CAPS=1` on the phone. Highlights:
    shaderInt64 1; bufferDeviceAddress 1 (VK_KHR_buffer_device_address 1 and VK_EXT_ 2); descriptor indexing
    (runtimeDescriptorArray, partiallyBound, update-after-bind limits 0xffffffff); timelineSemaphore 1;
    synchronization2 advertised; subgroupSize 128, stages 0x3f, operations 0xff; *not* advertised:
    subgroup_size_control, robustness2, dynamic_rendering, extended_dynamic_state, maintenance4,
    demote_to_helper_invocation, shader_atomic_int64, transform_feedback. `tools/pvr_caps.c` +
    `tools/gen_caps.py`/`pvr_caps_gen.h` (android-compat), enabled with `HWVK_CAPS=1`, lines prefixed "CAPS ".
  - **Interrupt analysis (offline):** ADT `rgx` has `spi(0x10d, IRQ_LEVEL_HIGH)` = INTID 301, level high, as the
    stock DT. MappleGIC's registerInterrupt sets group 1, priority 0xa0, level, route to CPU 0, then the IOKit
    vector; sleh_irq writes EOIR after the handler. PVRKM registers interrupt 0 of the `rgx` nub (PVRGPU's
    provider) and enables it; PVRGPU registers no interrupt, so there is no conflict. The handler runs in primary
    interrupt context and calls the DDK LISR directly (which reads/clears RGX_CR_IRQ_OS0_EVENT_* and schedules the
    MISR on a thread_call). In pvrkm5 the LISR *did* run (it sampled 2), so the GIC path works. "Missing
    interrupts" compares the FW's IRQ counter in FW memory with the value the LISR samples **from the same FW
    memory** when it fires; if those FW counter writes reach DRAM late or not at all (SLC-cached writes, see below),
    the LISR samples a stale count and the DDK reports missing interrupts even though the IRQs arrived. pvrkm7's
    dump line "System: GPU interrupt (SPI 269): N handler calls, M claimed" separates the two: N ≥ 5 means delivery
    is fine and the problem is write visibility.
  - **For the PVRGPU helper (DRAM writes):** with the km's own start sequence the firmware's writes *are* visible to
    the CPU (bFirmwareStarted polled OK, FW OS state "active", "Kernel CCB commands executed = 4", FW IRQ count 5),
    but the kCCB read offset (RO) stayed 0 and the kCCB return slot never changed. So some FW writes land, some do
    not. Differences between the km sequence (`rgxstartstop.c RGXStart`, volcanic) and PVRGPU's DMA test:
    1. **META master boot** (`RGX_CR_META_BOOT` = MODE_EN): META fetches its bootloader itself; the km does no
       slave-port memory accesses (`RGXDoFWSlaveBoot` false, so `RGXFabricCoherencyTest` did not run). PVRGPU used
       slave boot (META_BOOT 0) and slave-port/META DMA writes.
    2. Order: SYS_BUS_SECURE=0 → full soft-reset sequence (`RGXResetSequence`: JONES_ALL, +EXTRA, GARTEN, then
       release) → (ECC RAM init if present) → META_BOOT → `MTS_GARTEN_WRAPPER_CONFIG` = IDLE_CTRL_META →
       **MMU range registers for non-4K pages** (`RGXInitMMURangeRegisters`, MMU v4) → `ACE_CTRL` (MMU AW/AR
       write-back allocate, PM/MMU AxCACHE 0xF, COH_DOMAIN outer-shareable, NON_COH non-shareable) → CBASE contexts 0
       and 7 (same PC) → deassert META reset (SOFT_RESET 0).
    3. The META segment MMU data segments the FW uses come from the LDR plus `rgxlayer_impl.c` (cached/uncached
       outaddr tops with context 7 = FWIF); the firmware picks cached vs uncached per structure.
    4. FW memory is OS pages (scattered 16 KiB pages, IOBufferMemoryDescriptor, 40-bit mask), CPU-mapped
       write-combined for FW-shared structures; PVRGPU used one contiguous cached buffer + dc civac.
    Hypothesis consistent with both results: writes through the firmware's **uncached** data segment reach DRAM;
    writes through the **SLC-cached** segment stay in the SLC (PVRGPU's "META reads its own write, DRAM keeps 0"),
    and nothing flushes the SLC to DRAM. The kCCB RO / return slots may be among the SLC-cached writes. Things to
    check: whether the stock km sends SLC flush/invalidate (`RGXFWIF_KCCB_CMD_SLCFLUSHINVAL`) before reading them,
    the SLC/fabric settings MediaTek's GPUEB applies on power-on (MFG_TOP / MFG_RPC write-path registers), and
    whether the SLC writes back on eviction at all.
  - **Phone test plan (when the phone is free; one boot):**
    1. `devonn-test.sh pvrkm7 90 "wait 45" "<run line>"` with the run line of `scratchpad/pvrphone-run.txt` minus
       `HWVK_NO_DEVICE=1` plus `HWVK_CAPS=1`, after pushing the new probe/layer:
       `pushfile scratchpad/pvrphone/bin/{hwvk_probe,libandroid-compat.dylib,q.so} /private/var/root/ac/bin/...`.
    2. Expect: vkCreateInstance OK; ~390 "CAPS" lines (cut them out with `grep '^\[[0-9]*\] CAPS '` and diff
       against pvr-device-caps.txt); vkCreateDevice → FW boot.
    3. Read from the debug dump: "System: GPU interrupt ... N handler calls, M claimed", "Kernel CCB WO/RO",
       "commands executed", "FW IRQ count", whether `RGXWaitForKCCBSlotUpdate` still times out, and the vkCreateDevice
       result. If the log has no PVR lines at all (as pvrkm6), check the launchd boot-args line for mp_pvr.
    4. If vkCreateDevice succeeds: the probe continues to vkAllocateMemory + vkMapMemory (MAPPLE_PVR_MMAP) + write/
       read; then build with mp_pvrkm=1.
- **Host vkCreateDevice crash (from android-compat DESIGN.md §10), fixed 30 Nov:** it was connect-only mode
  (mode 1, the host default then): RGXInit never ran, so `RGXTDMGetSharedMemory` handed out NULL shader PMRs
  (crash in PMRMakeLocalImportHandle), and later a memory context without RGX registration crashed on destroy.
  Now: `rgxtdmtransfer.c` returns NOT_READY for missing TQ shaders (`mapple`); connect-only refuses the RGX
  device bridges (groups ≥ 128) and MM DEVMEMINTCTXCREATE with ENOTTY; the host km backend defaults to mode 2
  (init without firmware) when `PVR_FW_DIR` points at rgx.fw/rgx.sh, else mode 1. Result: hwvk_probe_km and
  icd_probe_km both get to vkCreateDevice and fail cleanly with -3 at the first firmware command (mode 2), or at
  the refused bridge (mode 1); no crashes. Not in `boot-pvrkm7.img` (only affects mode 1; the phone plan uses 3).
- Phone layout (persists on the data partition): `/private/var/root/ac/bin/{hwvk_probe,libandroid-compat.dylib,q.so}`,
  `/private/var/root/ac/root/{vendor/lib64/{hw/vulkan.mtk.so,libsrv_um,libusc,libufwriter,libmpvr}.so,
  vendor/build.prop, system/lib64/*.so (stubs + libc++.so)}`; run line in
  `scratchpad/pvrphone-run.txt` (pass the HAL's full path as argv[1]).

- **The pvrkm4 META fault is a CBASE setup mismatch, not the lost DRAM writes** (PVRGPU helper, 29 Nov). The stock
  `rgx.fw` is the **trusted-device** build, and with `SUPPORT_TRUSTED_DEVICE` the DDK uses two FW MMU contexts
  (`hwdefs/volcanic/km/rgxdefs_km.h`: `MMU_CONTEXT_MAPPING_FWPRIV 0`, `MMU_CONTEXT_MAPPING_FWIF 7`); without it both
  are 0 and `RGXInitBIF` (`rgxstartstop.c` ~l.221, `#if FWIF != FWPRIV`) never programs context 7. The firmware
  then reads its FWIF data (SYSINIT at 0xE1C3FF0000) through context 7, whose `RGX_CR_MMU_CBASE_MAPPING` is still
  invalid: exactly "PC = 7, Fault (Cat Base Reg)". `RGX_CR_MMU_CBASE_MAPPING` is a register, so DRAM writes play no
  part. Fix in the km: program context 7 with the same PC (e.g. `MMU_CONTEXT_MAPPING_FWIF 7` in the XNU config, or the
  second CBASE write unconditionally); PVRGPU's own test maps contexts 0 and 7 this way and META reads through both.
  Expect more TD-vs-non-TD layout differences after that (the FW's segment setup uses context 7 for FWIF data).
  The DRAM-write problem will bite next: FW writes to host-visible memory are lost (cached-SLC writes stay readable
  to META itself, so the FW can run a while before it shows).

Fixes this phase:
- The published km source is **newer than the stock km** with the same version string: it has the
  "PM Meta Protected" heap and enforces that PM buffers live there (`RGXValidateAddressPermissions`,
  `AcquireValidateRefCriticalBuffer`); the stock `pvrsrvkm_mt6855_sec.ko` has neither, and the stock userland puts
  PM buffers (PMMETA_PROTECT flag) in the General heap. Both checks are relaxed for XNU (`PVRXnuStockHeapPolicy`,
  rgxutils.c `mapple`, and a replacement validator in pvr_xnu_module.c).
- Connect-only: the FW-written alignment list doesn't exist, so the alignment check is skipped (logged once).
- `mp_pvrkm=3`: initialise without firmware (MMU, RGXInit: FW image, heaps, shaders; sync contexts) and mark the
  device active with power OFF; the first FW command then powers on and waits.
- PVRSRV_ENABLE_CCCB_GROW off (needs sparse PMRs).
- android-compat: `mrs Xt, CTR_EL0` traps at EL0 on Darwin (libsrv_um's cache ops); the loader rewrites it to
  `movz Xt, #4, lsl #16` (64-byte D lines, minimum I line). mmap/munmap go through the fd of the connection that
  owns the PMR.
- Bridge trace: `mp_pvrkm_dbg=2` (kernel) / `ACOMPAT_KM_TRACE=1` (host).

Status 29 Nov 2026. Kernel tree: `kernel/mediatek/common/gpu/pvr/`. Plan and hardware: [PLAN.md](PLAN.md). User
side: [../android-compat/DESIGN.md](../android-compat/DESIGN.md), interface:
[../android-compat/DEVICE-INTERFACE.md](../android-compat/DEVICE-INTERFACE.md) (implemented as proposed, see §4).

## 1. What works

- **The whole km compiles and links into the devonn kernel.** 104 DDK sources (services server, volcanic device
  layer, 23 generated bridges incl. rgxray, shared code) + the XNU OS layer: 904 km symbols in
  `kernel.development.mt6781`. Image **`out/target/product/devonn/boot-pvrkm2.img`** (sha256 `cb680f9ac980aca4…`),
  default command line: the km is **off** (`PVRKM::start` returns false without `mp_pvrkm`), so default boots are
  unaffected. Not run on the phone (phone reserved for other tests).
- **Build options**: `RGX_BUILD_OPTIONS_KM & 0xFFFF == 0x0010` (SUPPORT_RGX only), checked by an `#error` in
  `xnu/pvr_xnu_module.c`. Config = stock MediaTek values minus Linux-only options (`xnu/config_kernel_xnu.h`); the
  FW-layout-affecting options are kept (SUPPORT_POWMON_COMPONENT, SUPPORT_POWER_VALIDATION_VIA_DEBUGFS,
  SUPPORT_SOC_TIMER, RGX_FW_HEAP_SHIFT 26, …).
- **Host harness** (`gpu/pvr/host`, `make test`): the same km + OS layer built for macOS with the hardware stubbed
  (fake register file whose CORE_ID reads 35.3.408.101; ASan+UBSan). All checks pass:
  - driver init, `PVRSRVCommonDeviceCreate` (reads BVNC 35.3.408.101 from the "registers"), open = connection;
  - `DRM_IOCTL_VERSION` (0xc0406400) → "pvr" 1.15.6133110, `SET_VERSION` (0xc0106407);
  - **`PVR_SRVKM_CMD` (0xc0206440) SRVCORE/CONNECT with libsrv_um's exact input** (0x80000010, 6133110,
    0x0001000f, 0x20; in 16 / out 17 bytes) → `PVRSRV_OK`, packed BVNC 0x0023000301980065; a client without
    SUPPORT_RGX is refused (BUILD_OPTIONS_MISMATCH);
  - global event object acquire/open/wait-timeout/close; MM/PHYSMEMNEWRAMBACKEDPMR 64 KiB → `MAPPLE_PVR_MMAP`
    (0xc0286441) → zeroed, writable → `MAPPLE_PVR_MUNMAP` (0x80106442) → PMRUNREFUNLOCKPMR; UMA and LMA heaps;
  - `/dev/pvr_sync` RENAME / FORCE_SW_ONLY.
  - `pvrkm_host -fw` (with `PVR_FW_DIR` = stock vendor firmware): the full `PVRSRVCommonDeviceInitialise` runs:
    loads `rgx.fw` and `rgx.sh`, processes the META LDR image, builds the FW heaps and MMU tables, powers the
    "GPU" through the system layer and starts META, then times out waiting for the firmware (no GPU behind the
    fake registers) and prints the DDK debug dump. So everything up to the hardware handshake is exercised.

## 2. Layout

| path | what |
|---|---|
| `gpu/pvr/ddk/` | Motorola's `gpu_rgx/m1.15RTM26133109` (pvrversion 6133110), Dual MIT/GPLv2, rogue dirs and MediaTek's GPL-only files (`rgx_mtk/`, `mtk_*.h`, config headers) left out. **17 lines patched in 10 files**, each marked `mapple`: OS selection (`img_types.h`, `img_defs.h`, `lock_types.h`), and treating `PVR_XNU` like Linux where the generic branch would be wrong: real RW locks and bridge copy (`osfunc.h`), per-connection OS data (`osconnection_server.h`), AppHints (`oskm_apphint.h`, `os_srvinit_param.h`, `rgxsrvinit.c`), DMABUF bridge slot (`pvr_bridge.h`), PDUMP no-op macros (`pdump_km.h`) |
| `gpu/pvr/xnu/` | the OS layer (env/xnu equivalent), plain C over DDK headers + `pvr_xnu_os.h`: `osfunc_xnu.c` (atomics, locks, strings, clocks, registers, cache ops, contiguous pages, threads, MISR), `allocmem_xnu.c`, `event_xnu.c` (Linux event.c semantics), `handle_xnu.c` (IDR-like handles), `apphint_xnu.c` (stock defaults; boot-arg `mp_pvrkm_ah=Name:value`), `pvr_xnu_debug.c`, `osconnection_xnu.c`, `fwload_xnu.c`, `physmem_osmem_xnu.c` (OS-RAM PMR factory), `pmr_os_xnu.c` (user mappings), `sysconfig_xnu.c` (system layer), `pvr_xnu_module.c` (driver/device init, open/close, ioctls), `stubs_xnu.c` (dma-buf, native fences: not yet) |
| `gpu/pvr/xnu/pvr_xnu_os.h` | ~60 `pxk_*` primitives; implemented by `xnu/pvr_xnu_kern.c` (BSD: heap, locks, sleeps, thread_call, copyin, vnode firmware, dcache, the clone char devices) + `iokit/Kernel/arm/PVRKM.cpp` (IOKit: physical memory, kernel/user mappings, IRQ, power, platform), and by `host/pvr_xnu_host.c` |
| `gpu/pvr/xnu/pvr_xnu_uapi.h` | ioctl numbers/structs shared with user space |
| `gpu/pvr/build/` | generated (`tools/gen_build.py`): 119 wrappers `pvrkm_<name>.c` (XNU's config build names objects by basename) and `pvrkm.mk` (per-object `-include config -I… -w`, MT6781 only), included from `bsd/conf/Makefile.template`; the wrapper list is a generated block in `bsd/conf/files` |
| `xnu/kinclude/` | kernel-only `assert.h limits.h inttypes.h string.h errno.h stdio.h` stand-ins for the DDK TUs |

Other build edits: `iokit/conf/files.arm64` (PVRKM.cpp), `iokit/KernelConfigTables.cpp` (PVRKM matches the
`PVRGPU` service). To add a DDK file: append to `xnu/ddk_sources.txt`, run `tools/gen_build.py`.

## 3. Boot-args

- `mp_pvrkm=1`: full; the firmware boots on the first open of `/dev/dri/renderD128` (as Linux without
  SUPPORT_FWLOAD_ON_PROBE). `mp_pvrkm=2`: **connect-only**: services up, nodes made, connections accepted, the
  firmware is never booted (CONNECT and the memory bridges work; anything needing the FW fails). Needs `mp_pvr`
  set (PVRKM starts only when PVRGPU has powered the GPU).
- `mp_pvrkm_mb=N`: an N MiB contiguous carve-out → one LMA heap (contiguous GPU memory, easier to debug);
  default UMA (OS pages, as stock).
- `mp_pvrkm_dbg=1`: PVR_DBG_MESSAGE logs. `mp_pvrkm_ah=Name:value`: one AppHint.
- Firmware files on the root: `/usr/share/firmware/pvr/rgx.fw` and `rgx.sh` (copy from
  `stock/devonn-vendor/firmware/`; not on the phone yet). The km asks for `rgx.fw.35.3.408.101` and falls back to
  the plain names.

## 4. Kernel ↔ user interface (DEVICE-INTERFACE.md: implemented as proposed)

- `/dev/dri/renderD128`, `/dev/pvr_sync`: devfs **clone** nodes; each open gets a minor = one connection.
- ioctls with BSD encodings (`_IOWR` identical to Linux; user side swaps `_IOW`/`_IOR` bits, `_IO` → IOC_VOID; the
  km also accepts the raw Linux 0x5705).
- `MAPPLE_PVR_MMAP` 0xC0286441 / `MAPPLE_PVR_MUNMAP` 0x80106442 with the proposed structs. fd == -1: PMR handle =
  `offset >> 14` (`>> 12` if only 4 KiB-aligned); MAP_FIXED honoured, otherwise anywhere; mappings dropped on
  close. **fd >= 0 (dma-buf) returns ENOTSUP** until dma-buf fds exist.
- Not yet: dma-buf fds (DMABUF export/import return NOT_SUPPORTED), sync_file fence fds (SW_SYNC create/inc
  return ENOTSUP; the services native-fence functions are stubs).

## 5. Interface used from PVRGPU.cpp (PVRGPU.h, owned by the PVRGPU helper)

- `pvrgpu_get_info()`: RGX register PA/size, PVRGPU's uncached mapping (the km uses it instead of mapping again),
  IRQ number, core clock (kHz → RGX_TIMING ui32CoreClockSpeed).
- `pvrgpu_set_power(on)`: called from the system layer's pre-power (off) and post-power (on) callbacks, the order
  MediaTek's `MTKSys{Pre,Post}PowerState` use.
- The interrupt is registered by PVRKM on PVRGPU's provider (ADT `rgx` node, interrupt index 0); the DDK LISR runs
  in primary interrupt context, its MISR on a thread_call. PVRGPU must not register that interrupt itself.

## 6. Remaining work (estimates, one person)

| item | estimate |
|---|---|
| **GPU writes to DRAM** (PLAN.md §7, other helper): blocks everything past CONNECT on the phone | — |
| First phone runs: connect-only, then full FW boot; fix what the hardware shows (MMU/PC setup, SLC, the FW start sequence vs PVRGPU's own resets, IRQ) | 3-7 days |
| Native fences: sync_file fd type (fileglob + fo_select/fo_ioctl), SW timelines on /dev/pvr_sync, `pvr_sync_*` (Linux pvr_sync_file.c/pvr_fence.c, ~2k lines on dma_fence) | 1-1.5 weeks |
| dma-buf stand-in: fd type wrapping a PMR, export/import, `MAPPLE_PVR_MMAP` on it; IOSurface link for WSI | 1 week |
| Sparse PMRs (OS factory + CPU remap), page pools, process stats | 3-5 days |
| Power management (APM idle → `pvrgpu_set_power(0)`), DVFS, watchdog behaviour on XNU, suspend | 3-5 days |
| Debug info (DI) back end (sysctl or a node) for the DDK's debug dump; quieter failure dump | 2 days |

## 7. First on-phone test (after the DRAM-write fix)

1. Put `rgx.fw`/`rgx.sh` in `/usr/share/firmware/pvr/`.
2. Build `devonn-build.sh pvrkm3 mp_pvr=<the level PVRGPU uses for a powered, clocked GPU> mp_pvrkm=2` and boot:
   expect `PVRKM: ... services 1.15@6133110 up` and `/dev/dri/renderD128 … made`. Then run android-compat's `xnu`
   backend `vkCreateInstance` (or a 30-line C client doing VERSION + CONNECT): expect CONNECT `PVRSRV_OK` with BVNC
   0x0023000301980065. This needs no GPU writes and checks the whole kernel path on the phone.
3. Then `mp_pvrkm=1`: the first open boots META; success = `PVRKM: device initialised (firmware running)`
   instead of `PollForValueKM: Timeout` + the debug dump; the dump's FW trace section tells where META stopped.
