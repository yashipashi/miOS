# M4 + M6 design: the ICD shim, WSI, gralloc/AHB on IOSurface, fences, and MapplePVRMetal.bundle

Status: **design**, 29 Nov 2026. Nothing here is implemented. Inputs are [DESIGN.md](DESIGN.md) (architecture,
milestones M4 and M6), [DEVICE-INTERFACE.md](DEVICE-INTERFACE.md) (the km contract), [INVENTORY.md](INVENTORY.md),
`mapple/gpu/powervr/PLAN.md` §5, the metal2vulkan fork (`mapple/gpu/metal2vulkan`, MAPPLE.md), the Mali Metal plugin
(`mapple/gpu/mali/driver/metal`, `kernel/.../iokit/Kernel/arm/MappleGPU.cpp`), MappleSurface (our IOSurface kext,
`kernel/mediatek/common/iokit/Kernel/arm/MappleSurface.{h,cpp}`), and the UniXNU AdrenoMetal and Dracen-W MaliMetal
ports.

Facts checked for this design (vendor tree `scratchpad/dl/vx`, the metal2vulkan sources):
- `vulkan.mtk.so` and `libIMGegl.so` both reach gralloc only through **`mtk_gralloc_get_module`** (libPVRMtkutils,
  which our shim serves). In the stock library it builds `/vendor/lib64/hw/gralloc.<platform>.so`, loads it with
  `android_load_sphal_library`, `dlsym`s `HMI` and checks the module id. Today our stand-in fails, which is the
  `gralloc_open_gralloc()` error in `eglInitialize`.
- `gralloc.rogue.so` (gralloc1, exports `HMI`) allocates through **libdmabufheap** (`CreateDmabufHeapBufferAllocator`,
  `DmabufHeapAlloc`). It imports buffers with `PVRSRVDmaBufImportDevMem` and uses `RGXTDM*` transfer contexts and
  `ion_import`. It is a full services client over libsrv_um.
- `vulkan.mtk.so` imports `AHardwareBuffer_{allocate,describe,acquire,release,getNativeHandle,createFromHandle}`, but
  **not `lock`/`unlock`**.
- metal2vulkan's runtime **never creates a swapchain**. The consumer owns it and wraps its images with
  `Device::new_drawable_texture` (`texture.rs:1432`). `floor.rs` lists `VK_KHR_surface` and `VK_KHR_swapchain` only
  because the consumer is expected to present. An IOSurface-like import already exists:
  - `Device::import_dma_buf(fd, len)` (`import.rs:473`) gives a block;
  - `Buffer::new_texture` puts a LINEAR image over it **in place**, with a `VK_QUEUE_FAMILY_FOREIGN_EXT` acquire;
  - where the driver's linear image cannot hold it, the runtime falls back to "the counted copy" (`check_over`).
- The km has the DMABUF bridge compiled in, but `PhysmemImportDmaBuf`/`PhysmemExportDmaBuf` and `pvr_sync` are stubs
  (`gpu/pvr/xnu/stubs_xnu.c`; KM-PORT.md estimates 1 week and 1–1.5 weeks).
- MappleSurface accepts IOSurface shared events and ignores them. It already tracks a GPU fence per surface
  (`gpuFence`, K0i promises), which the display (MappleFramebuffer) and `IOSurfaceLock` wait for, but only for
  `MappleGPUFence`.

---

## 1. The ICD shim: `libvulkan_pvr.dylib`

### 1.1 Decision: metal2vulkan bypasses the loader; the Khronos loader is optional, for tools only

metal2vulkan already supports running without a loader, with no patch. `Instance::with_drivers(Some(path), exts, &[])`
loads the library at `path` with `ash::Entry::load_from`, which only needs it to export `vkGetInstanceProcAddr`. With
no drivers given it does not ask for `VK_LUNARG_direct_driver_loading` (`instance.rs`, `enabled()` with
`direct = false`). So the shim exports **both** interfaces:

| export | used by |
|---|---|
| `vkGetInstanceProcAddr` (the five global commands come through it) | metal2vulkan in the bundle (loaderless), `hwvk_probe`-style tests |
| `vk_icdNegotiateLoaderICDInterfaceVersion`, `vk_icdGetInstanceProcAddr`, `vk_icdGetPhysicalDeviceProcAddr` | a Khronos loader: tools (vulkaninfo, vkcube, CTS subsets), direct driver loading or a manifest |

Why loaderless in production:
- one less library in backboardd;
- no layer or manifest search on a system that has neither;
- no trampoline per call;
- no question about the loader's iOS build.

The loader adds nothing the bundle uses. Validation layers run on the host (macOS) build instead.

**For tools, the Khronos loader** is Vulkan-Loader ≥ 1.3.230 (direct driver loading; interface version 7), built as
a dylib for `iphoneos` arm64 with the Xcode 15.4 SDK, as android-compat is (`make IOS=1`). Given the shim through
`VkDirectDriverLoadingListLUNARG` (exclusive mode), the loader skips manifest discovery. Whether upstream's CMake
builds for iOS unpatched is open question Q9. The fallback is a JSON manifest in
`/usr/local/share/vulkan/icd.d/pvr_icd.json` pointing at the dylib.

### 1.2 Files

```
mapple/gpu/android-compat/icd/
  icd.c            exports; one-time init (load closure, open HAL); global commands
  dispatch.c       name → PFN tables: intercepted commands, else the HAL's GetInstanceProcAddr / GetDeviceProcAddr
  ext_filter.c     instance/device extension lists and create-info rewriting
  objects.c        side tables (VkInstance/VkPhysicalDevice/VkDevice/VkQueue → shim state), lock-free reads
  wsi_surface.c    VK_KHR_surface + VK_EXT_metal_surface + VK_EXT_headless_surface (§2.4)
  wsi_swapchain.c  VK_KHR_swapchain on VK_ANDROID_native_buffer (§2.4)
  icd.exports      exported symbol list
```

It builds as `build-ios/libvulkan_pvr.dylib` and links `libandroid-compat.dylib`.

### 1.3 Init

On the first call to any export, under `dispatch_once`:
1. `acompat_install_hooks()`.
2. Set the Android root from the bundle, through an API rather than `setenv` (backboardd's environment is not
   ours): add `acompat_set_root(const char *)` to `acompat.h`.
3. Through the q linker, `dlopen("/vendor/lib64/hw/vulkan.mtk.so")` (resolved under the root), then `dlsym(HMI)`.
4. `HMI.common.methods->open(&HMI.common, "vk0", &dev)`, giving
   `hwvulkan_device_t {common, EnumerateInstanceExtensionProperties, CreateInstance, GetInstanceProcAddr}`.

This is exactly `tools/hwvk_probe.c` steps 1–2, moved into a library. A failure leaves every export returning
`VK_ERROR_INITIALIZATION_FAILED`, never a crash, so the bundle can return nil and CoreAnimation keeps its software
path.

### 1.4 What the shim intercepts

Everything else goes **straight to the driver's PFN**. ELF↔Darwin calls need no thunks (DESIGN §2.4,
`tools/vk_abi_check.py`).

| command | shim behaviour |
|---|---|
| `vkEnumerateInstanceVersion` | 1.1.170 from the HAL; the HAL has no such entry point, so take it from `GetInstanceProcAddr(NULL, …)` as M1 does |
| `vkEnumerateInstanceExtensionProperties` | HAL list **+** `VK_KHR_surface`, `VK_EXT_metal_surface`, `VK_EXT_headless_surface`, `VK_KHR_get_surface_capabilities2` |
| `vkCreateInstance` | strip the shim's own extension names before calling `dev->CreateInstance` (the 1.1 driver rejects unknown names); keep `apiVersion` (a 1.1 implementation must accept any `apiVersion` ≥ 1.1); create side-table entry |
| `vkEnumerateDeviceExtensionProperties` | driver list **−** `VK_ANDROID_native_buffer` **+** `VK_KHR_swapchain`, `VK_EXT_swapchain_maintenance1` (optional) |
| `vkCreateDevice` | where the app enables `VK_KHR_swapchain`: replace it by `VK_ANDROID_native_buffer` (the Android loader does the same); record queue families |
| `vkGetInstanceProcAddr` / `vkGetDeviceProcAddr` | shim PFN for every intercepted name and WSI command; else the driver's PFN (device-level: through the driver's own `vkGetDeviceProcAddr`) |
| `vkGetPhysicalDeviceSurface*`, `vkCreate*SurfaceEXT`, swapchain commands | implemented in `wsi_*.c` |
| `vkGetDeviceQueue{,2}`, `vkAllocateCommandBuffers` | loaderless: pass through. Under a loader: the loader sets its dispatch itself (§1.5) |
| `vk_icdGetPhysicalDeviceProcAddr` | the same table as `vkGetInstanceProcAddr`, restricted to physical-device commands; NULL for unknown names, as the interface requires |

`vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *v)`: `*v = min(*v, 7)`. Fail below 5: interface 5 is the first
that lets a 1.1 ICD take a 1.3 `apiVersion`.

### 1.5 Dispatchable objects

The Android contract (`hwvulkan.h`) puts `hwvulkan_dispatch_t { uintptr_t magic; }` at offset 0 of every dispatchable
object. Its value is `HWVULKAN_DISPATCH_MAGIC` = 0x01CDC0DE, and the platform loader overwrites that slot with its
dispatch pointer. The Khronos ICD contract is the same: `ICD_LOADER_MAGIC` = 0x01CDC0DE, and `loader_set_dispatch`
overwrites the word.

**So the HAL's VkInstance, VkPhysicalDevice, VkDevice, VkQueue and VkCommandBuffer are already valid ICD objects.**
The driver never reads slot 0 after creating an object, because on Android it belongs to the loader.

Rules for the shim:
- **No wrapping** of dispatchable handles. The shim's state lives in side tables keyed by the handle value
  (`objects.c`: an open-addressing table, writes under a lock, lock-free reads).
- Loaderless: slot 0 keeps the magic. Nobody dispatches through it, because metal2vulkan calls PFNs from
  `vkGet*ProcAddr`.
- Under a loader: the loader writes its pointer into slot 0 of VkDevice, VkQueue and VkCommandBuffer. VkInstance and
  VkPhysicalDevice are the loader's own trampoline objects; the loader maps them back to the ICD's handles before
  calling the shim.
  - Debug check (`ACOMPAT_VERBOSE`): on `vkCreateDevice`, `vkGetDeviceQueue` and `vkAllocateCommandBuffers` returns,
    assert `*(uintptr_t*)h == 0x01CDC0DE` before the loader sees the object.
- `VkSurfaceKHR` and `VkSwapchainKHR` are non-dispatchable shim objects (pointers cast to `uint64_t`). Under a
  loader with interface ≥ 3, the loader calls the ICD's `vkCreateMetalSurfaceEXT` and keeps the ICD's surface
  handle in its `VkIcdSurface`. The shim gets its own handle back.

Callbacks from ELF into Darwin are plain non-variadic C calls (`VkAllocationCallbacks`, debug-utils messengers), so
they are ABI-safe.

**Effort: 4–5 days**, including tests: an M1-style host probe against `ACOMPAT_DEVICE=mock`, and vulkaninfo through
the loader once the km answers.

---

## 2. WSI: presenting metal2vulkan's output on iOS

### 2.1 Decision: no VkSwapchain on the Metal path; IOSurface → dma-buf fd → VkImage in place

On iOS, `CAMetalLayer` allocates its drawables' IOSurfaces itself (in the client process). It then asks the layer's
`MTLDevice` (our plugin) for `-newTextureWithDescriptor:iosurface:plane:`. `-[CAMetalDrawable present]` hands the
IOSurface to the render server, backboardd, which composites it with its own MTLDevice or scans it out. So:
- the plugin never sees a window, only IOSurfaces;
- each IOSurface becomes a texture through the runtime's existing dma-buf path.

```
-newTextureWithDescriptor:d iosurface:s plane:p        (MPVRDevice, any process)
  fd  = ioctl(renderD128, MAPPLE_PVR_IOSURFACE_FD, {IOSurfaceGetID(s), p})        km: dma-buf fd over the surface
  blk = device.import_dma_buf(OwnedFd(fd), IOSurfaceGetAllocSize(s))              metal2vulkan import.rs
          └ vkGetMemoryFdPropertiesKHR(DMA_BUF) / vkAllocateMemory(ImportMemoryFdInfoKHR)
              └ libsrv_um PVRSRVDmaBufImportDevMem → DMABUF bridge → km PhysmemImportDmaBuf(fd) → PMR
  buf = blk.new_buffer(0, len);  tex = buf.new_texture(d, planeOffset(s,p), IOSurfaceGetBytesPerRowOfPlane(s,p))
          └ in place: VkImage LINEAR, bound at the offset, move home acquires from VK_QUEUE_FAMILY_FOREIGN_EXT
          └ else (pitch/format not linear-capable): runtime's copy form, logged once per format
```

The `MTLTexture` the plugin returns keeps the `IOSurfaceRef` (for `-iosurface` and `-iosurfacePlane`) and the
metal2vulkan `Texture`. The `CAMetalDrawable` texture is that object.

Consequences:
- **metal2vulkan's floor no longer needs `VK_KHR_surface`/`VK_KHR_swapchain`.** Patch **P8** (fork, behind
  `METAL2VULKAN_FLOOR=vk11`) drops them from `INSTANCE_EXTENSIONS`/`DEVICE_EXTENSIONS`. This matches AdrenoMetal's
  "non-presenting instance creation". Until P8 lands, the shim advertises both (§1.4) and nothing calls them.
- `Device::new_drawable_texture` and `CommandBuffer::present_drawable` are unused. `-presentDrawable:` on our command
  buffer becomes "add a scheduled handler that calls `[drawable present]`", as Metal does.
- The display's synchronisation is implicit, through the IOSurface's kernel fence (§4.2).

Rejected alternatives:
- **VkSwapchain plus a blit into a drawable.** It costs an extra full-screen copy per frame and an extra image pool,
  and CA still needs IOSurfaces.
- **The Mali libdrm-xnu trick**: a "dma-buf fd" that is a temporary file plus a user-space table
  (`xf86drm_xnu.c:428`). The closed libsrv_um passes the fd number to the km through the DMABUF bridge, so the km
  itself must resolve it. A variant that intercepts bridge group 11 in android-compat and rewrites the fd is
  possible but fragile (sparse imports, `PVRSRVDmaBufSparseImportDevMem`). Keep it only as a test path for host runs.

### 2.2 km: one dma-buf fd type with two backings

This is km-owned work, proposed here and to be copied into DEVICE-INTERFACE.md §4 when agreed. The km already
plans an "XNU fd type wrapping a PMR / an IOSurface" (`stubs_xnu.c`). Proposal: one fileglob type `pvr_dmabuf` with
km `fileops` (`fo_close`, `fo_select` (always ready), `fo_ioctl` for the queries below, `fstat` = `S_IFCHR`):

```c
struct pvr_dmabuf {
	enum { PVR_DMABUF_PMR, PVR_DMABUF_IOSURFACE } kind;
	PMR               *pmr;        /* PMR kind: the exported PMR (ref held); IOSURFACE kind: created on first import */
	MappleSurface     *surface;    /* IOSURFACE kind: retained; its ->memory is the IOMemoryDescriptor */
	uint32_t           plane;      /* IOSURFACE kind */
	uint64_t           offset, size;  /* plane start .. end of the allocation, in bytes */
};
```

ioctls on the render node, BSD encoded (DEVICE-INTERFACE §2):

| ioctl | in → out | |
|---|---|---|
| `MAPPLE_PVR_IOSURFACE_FD` `_IOWR('d',0x43, {u32 surface_id, u32 plane, s32 fd_out, u32 flags})` | IOSurface id → new fd | `mapple_surface_copy(id)`; caller must be able to look the surface up (same rule as IOSurfaceLookup) |
| `MAPPLE_PVR_DMABUF_INFO` `_IOWR('d',0x44, {s32 fd, u32 kind, u32 surface_id, u32 plane, u64 size})` | fd → what it is | lets user space find the IOSurface behind a gralloc buffer |
| `MAPPLE_PVR_DMABUF_SURFACE` `_IOWR('d',0x45, {s32 fd, u32 w, h, bpr, pixelFormat, u32 surface_id_out})` | PMR dma-buf → a **formatted** IOSurface over the same pages | for gralloc/swapchain buffers handed to CA (§3) |
| `MAPPLE_PVR_SURFACE_FENCE` / `MAPPLE_PVR_SURFACE_GET_FENCE` | §4.2 | |

`PhysmemImportDmaBuf(fd)`:
1. `fp_lookup` the fd in the caller.
2. If it is a `pvr_dmabuf` of kind PMR, take a reference to that PMR (same device). This also covers the round trip
   of a buffer the process exported.
3. If it is of kind IOSURFACE, create a PMR through a new factory **`physmem_iosurface.c`**:
   - `prepare()` the descriptor;
   - collect 4 KiB device pages with `getPhysicalSegment`;
   - take the CPU cache mode from `surface->cacheMode`, `uiLog2Contiguity` = 12;
   - on PMR free: `complete()` and release the surface.

   The Mali kernel's `VGPU_SEL_IMPORT_IOSURFACE` (MappleGPUUserClient.cpp) is the precedent for wiring and walking a
   surface.
4. Otherwise `PVRSRV_ERROR_BAD_MAPPING`.

`MAPPLE_PVR_MMAP` with a dma-buf fd (DEVICE-INTERFACE §3) maps `surface->memory` or the PMR into the caller.

`MAPPLE_PVR_DMABUF_SURFACE` needs one new MappleSurface entry point:
`mapple_surface_create_memory(IOMemoryDescriptor *, geometry)`. It works like `mapple_surface_create_physical` (the
panel framebuffer) but over an existing descriptor, so a gralloc buffer and a CA-visible IOSurface share pages
without a copy. The MappleSurface owner adds it.

**Effort (km side):** 1 week for the dma-buf type plus PMR export/import (KM-PORT.md), +3 days for the IOSurface
factory and `DMABUF_SURFACE`, +1 day for the MappleSurface entry point. **User side:** 3–4 days for the plugin path
above and an on-device test that clears an IOSurface with Vulkan and reads it back with `IOSurfaceLock`.

### 2.3 Format, pitch and cache questions the import depends on

- **Linear capability:**
  - `vkGetPhysicalDeviceImageFormatProperties2` with `VkPhysicalDeviceExternalImageFormatInfo(DMA_BUF)`, LINEAR,
    COLOR_ATTACHMENT|SAMPLED, for `B8G8R8A8_UNORM/SRGB`, `R16G16B16A16_SFLOAT`, `A2B10G10R10` and `R8_UNORM` (CA's
    formats). metal2vulkan checks this itself and falls back to the copy form.
  - Measure at M5 (Q1).
- **Row pitch:**
  - The in-place image needs `vkGetImageSubresourceLayout(LINEAR).rowPitch` to equal the IOSurface's `bytesPerRow`.
  - MappleSurface's limits selector (13) tells IOSurface.framework the bytes-per-row alignment mask. Set it to the
    PVR linear pitch alignment once measured, so CA's surfaces are born importable in place.
  - Report the same value as `iosurfaceTextureAlignmentBytes` in `_MTLDevice _limits`, as VMDevice does
    (`VMDevice.m:325`).
- **Compression:** FBC/PVRIC must stay off for anything CA reads. Our images are LINEAR, so this matters only for
  gralloc (§3: `mtk_usage_alloc_no_fbc`, `IsPVRICSupportFotmat`).
- **Coherency:** whether the BXM snoops CPU caches on MT6855 is unknown (Q2). If it does not, surfaces the GPU
  touches go through MappleSurface's existing `cpuDirty`/`gpuDirty` maintenance:
  - `mapple_surface_before_device_read` when a PMR over a surface is first used in a kick;
  - `mapple_surface_device_wrote` when its fence signals.

  The km's IOSurface factory calls these hooks, so no user-space policy is needed.

### 2.4 The minimal VK_KHR_swapchain in the shim (tools and plain-Vulkan clients only)

This is needed for vkcube, CTS WSI subsets and any later "Vulkan app on iOS" path, not for Metal. It is built on
`VK_ANDROID_native_buffer` the way Android's loader does it (`frameworks/native/vulkan/libvulkan/swapchain.cpp`),
with gralloc buffers whose memory is IOSurface-visible.

**Surfaces:**
- `vkCreateMetalSurfaceEXT(CAMetalLayer*)`: retains the layer.
- `vkCreateHeadlessSurfaceEXT`: images only, nothing is shown.
- Capabilities:
  - extent: the layer's `drawableSize`;
  - 2–3 images;
  - formats `B8G8R8A8_{UNORM,SRGB}`;
  - present modes FIFO (and MAILBOX later);
  - usage from `vkGetSwapchainGrallocUsage2ANDROID`'s inverse.

```c
struct pvr_swapchain {
	VkDevice dev; struct pvr_surface *surf; VkExtent2D extent; VkFormat format; uint32_t count;
	struct pvr_sc_image {
		buffer_handle_t      gralloc;     /* from gralloc.rogue (§3), IMG private handle with the dma-buf fd */
		struct ANativeWindowBuffer anwb;  /* common.magic '_bfr', version sizeof; width/height/stride/format/usage, handle */
		IOSurfaceRef         surface;     /* MAPPLE_PVR_DMABUF_SURFACE over the same pages, formatted */
		VkImage              image;       /* vkCreateImage + VkNativeBufferANDROID{handle, stride, format, usage, usage2} */
		int                  release_fd;  /* sync_file from vkQueueSignalReleaseImageANDROID, -1 if none */
		int                  acquire_fd;  /* sync_file the presentation engine gives back, -1 = idle */
		enum { FREE, ACQUIRED, PRESENTING } state;
	} img[3];
	pthread_mutex_t lock; pthread_cond_t freed;
};
```

**`vkCreateSwapchainKHR`:**
1. Gralloc usage comes from `vkGetSwapchainGrallocUsage2ANDROID(format, imageUsage, swapchainUsage)`, ORed with
   `mtk_usage_alloc_no_fbc`.
2. Allocate each buffer through gralloc.rogue (§3).
3. `MAPPLE_PVR_DMABUF_SURFACE` gives a formatted IOSurface over the same pages.
4. `vkCreateImage` with `VkNativeBufferANDROID` chained. The driver binds the gralloc memory itself; Android forbids
   `vkBindImageMemory` here.

**`vkAcquireNextImageKHR`:** wait for a FREE image (timeout respected), then call
`vkAcquireImageANDROID(dev, image, dup(acquire_fd) or -1, semaphore, fence)`. The driver turns the fd into the
semaphore/fence signal.

**`vkQueuePresentKHR`:**
1. `vkQueueSignalReleaseImageANDROID(queue, waits, image, &release_fd)`.
2. `MAPPLE_PVR_SURFACE_FENCE(surface, release_fd, WRITE)` (§4.2).
3. On the main thread, `[CATransaction begin]; layer.contents = (__bridge id)surface; [CATransaction commit]`. A
   `CALayer` accepts an `IOSurfaceRef` as contents on iOS; the render server waits on the surface fence.
4. The previous image goes back to FREE once CA no longer uses it. CA gives no callback for that, so treat
   "IOSurface use count back to 0" (`IOSurfaceIsInUse`) as the release, polled when the app acquires.

**Effort: 4–5 days** after §3 works. It is not on the critical path to a Metal home screen.

---

## 3. AHardwareBuffer and gralloc on IOSurface

### 3.1 Decision: load the real `gralloc.rogue.so`, back libdmabufheap with IOSurface-backed fds

The vendor code never parses gralloc handles through the mapper 4.0 HIDL HAL. Both GL (WSEGL) and Vulkan get a
**gralloc1 `hw_module_t`** from `mtk_gralloc_get_module(id, &module)`. IMG's private handle layout
(`IMG_native_handle_t`) and its perform/getFunction extensions are what `vulkan.mtk.so` and `libIMGegl.so` expect,
and only `gralloc.rogue.so` produces them exactly. So:
- load it as one more ELF image, with its dependencies already in the closure (libsrv_um, libPVRMtkutils);
- serve the parts below it:

| import of gralloc.rogue.so | served as |
|---|---|
| `CreateDmabufHeapBufferAllocator` / `FreeDmabufHeapBufferAllocator` | a dummy allocator object |
| **`DmabufHeapAlloc(alloc, heap, len, flags, align)`** | `IOSurfaceCreate` of a blob surface (`kIOSurfaceWidth = len`, height 1, bpe 1, `kIOSurfaceIsGlobal` false), then `MAPPLE_PVR_IOSURFACE_FD(id, 0)` → fd. Every gralloc buffer is an IOSurface from birth, and `PVRSRVDmaBufImportDevMem` takes the §2.2 path |
| `ion_import`, `ion_free`, `ion_close`, `ion_custom_ioctl` (libion, libion_mtk) | `ion_import` = dup of the fd; the rest return 0 or -ENOTTY (MTK secure and physical-address queries are unused) |
| `gralloc_extra_*`, `ge_alloc`, `ge_release`, `mtk_usage_*`, `mtk_get_producers/consumers/usage_mode` | MediaTek metadata: `gralloc_extra_query` answers the few keys gralloc asks for (format, stride, alloc size) from its own handle; the others are no-ops. `mtk_usage_*` are data symbols: export their stock values |
| `gpudInitialize`, `gpudGrallocDumpAllocInfo`, `gpudFBCDisable` | no-ops (`g_gpud_context` = NULL, as for GL) |
| `android_load_sphal_library` (used by the stock libPVRMtkutils) | not needed: our `mtk_gralloc_get_module` stand-in loads gralloc.rogue.so through the q linker and returns its `HMI` after the same id check |

The fallback, only if gralloc.rogue.so proves unloadable (RTDM transfer contexts before M5, for example), is a
gralloc1 module of our own in the shim producing an `IMG_native_handle_t`-compatible layout, recovered from
`gralloc.rogue.so` disassembly. That costs +1.5 weeks and carries risk; avoid it.

### 3.2 AHardwareBuffer_* in the shim (`android_stubs.c` → new `shim/ahb.c`)

```c
struct acompat_ahb {                         /* returned as AHardwareBuffer*; layout private to us */
	_Atomic int          refs;
	AHardwareBuffer_Desc desc;               /* 40-byte bionic layout: width, height, layers, format, usage(u64), stride, rfu0, rfu1 */
	buffer_handle_t      handle;             /* gralloc.rogue handle (owns the dma-buf fd) */
	IOSurfaceRef         surface;            /* the blob IOSurface behind the fd (DMABUF_INFO), or a caller's */
	IOSurfaceRef         formatted;          /* lazily: DMABUF_SURFACE alias with the real geometry, for CA */
};
```

| AHB call | mapping |
|---|---|
| `allocate(desc, &out)` | desc → gralloc1 descriptor (`CREATE_DESCRIPTOR`, `SET_DIMENSIONS`, `SET_FORMAT`, `SET_CONSUMER/PRODUCER_USAGE` from AHB usage bits) → `ALLOCATE` → handle; stride via `GET_STRIDE`; `surface` via `MAPPLE_PVR_DMABUF_INFO` on the handle's fd |
| `describe` | the stored desc, stride filled in |
| `acquire` / `release` | refcount; on last release: gralloc `RELEASE` (closes the fd, PMR freed), `CFRelease` the IOSurfaces |
| `getNativeHandle` | `handle` |
| `createFromHandle(desc, h, CLONE or REGISTER)` | gralloc `RETAIN` (REGISTER) or `IMPORT` of a clone; surface found as in `allocate` |
| `lock(usage, fence, rect, &va)` / `unlock(&fence)` (not imported by vendor libs; for our own tests and GL apps) | `sync_wait(fence)` → gralloc `LOCK` (CPU mapping through `PVRSRVAcquireCPUMapping` → `MAPPLE_PVR_MMAP`); cache maintenance comes from the km's surface hooks (§2.3) |

Darwin-side helpers for the bundle and the swapchain:
- `acompat_ahb_from_iosurface(IOSurfaceRef, format, usage)`: wraps an existing IOSurface. It takes a fd with
  `MAPPLE_PVR_IOSURFACE_FD` and makes an IMG handle through gralloc `IMPORT` of a handle **built by gralloc itself**:
  allocate a 0-byte descriptor, then swap the fd. Whether gralloc.rogue tolerates that is Q3. Without it, only
  allocation goes gralloc → IOSurface, never the reverse, and that is enough for §2.4.
- `acompat_ahb_iosurface(AHardwareBuffer*)`: returns `formatted`.

### 3.3 EGL

With `mtk_gralloc_get_module` served, `WSEGL_InitialiseDisplay` should get past `gralloc_open_gralloc()`. The next
needs are:
- an `ANativeWindow` for window surfaces;
- pbuffers, which need only gralloc.

The window is `shim/anw.c`, a queue of gralloc buffers like §2.4:
- `dequeueBuffer` / `queueBuffer` carry sync_file fds;
- `query`/`perform` answer width, height, format, `NATIVE_WINDOW_CONCRETE_TYPE`, min undequeued = 1;
- presenting uses the same `layer.contents = formatted IOSurface` path.

GL has no iOS consumer in the Metal plan, so the target is `gl_probe` reaching the km and clearing a pbuffer.
**Effort:** 1 week for gralloc loading, libdmabufheap/libion stand-ins and AHB; +3 days for EGL init and pbuffer;
the ANativeWindow is optional.

---

## 4. Fences: sync_file ↔ Metal

### 4.1 What exists on each side

- **Driver:**
  - every external fence is a km **sync_file fd** (pvr_sync: `PVRSRVFenceExportI`/`ImportI`, poll = signalled);
  - Android drivers support `VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT` and
    `VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT` (copy transference) on binary objects;
  - timeline semaphores exist (`VK_KHR_timeline_semaphore`) but export only as OPAQUE_FD, if at all.
- **metal2vulkan:**
  - command-buffer completion, `addCompletedHandler` and `waitUntilCompleted` run inside the runtime on its own
    timeline semaphore and reaper threads (`complete.rs`, `reaper.rs`);
  - `MTLEvent`/`MTLSharedEvent` within one device map to its event support (`event.rs`).

  None of this needs fds.
- **Kernel (MappleSurface):** one GPU fence per surface that `IOSurfaceLock`, MappleFramebuffer and other GPU clients
  wait for, plus K0i "promises" for fences that do not exist yet at commit. The type is `MappleGPUFence` today.

### 4.2 Implicit sync on IOSurfaces (required for CA)

CoreAnimation assumes Apple's model: a surface written by a committed command buffer is safe to read by the display,
by backboardd's GPU work and by `IOSurfaceLock` without explicit fences. Design:

1. **MappleSurface generalisation** (kernel, MappleSurface owner): `gpuFence` becomes an abstract
   `MappleSurfaceFence : OSObject` with `virtual bool signalled()`, `virtual IOReturn wait(uint64_t timeoutMs)` and
   `virtual void notify(callback)`.
   - `MappleGPUFence` (Mali) and a new `PVRSyncFence` (wrapping the km's `PVRSRV_FENCE` / sync checkpoint) implement
     it.
   - `mapple_gpu_surface_idle` and the K0c display wait call the abstract methods.
   - Promises become a generic `MappleSurfacePromise` that resolves to any fence.
2. **ioctls** on the render node:
   - `MAPPLE_PVR_SURFACE_FENCE {u32 count; u32 surface_ids[]; s32 sync_fd; u32 flags (WRITE|PROMISE|RESOLVE); u64 promise_token}`.
     It attaches the sync_file's fence as the surface's last write, or a pending promise when `sync_fd = -1` with
     `PROMISE`.
   - `MAPPLE_PVR_SURFACE_GET_FENCE {u32 surface_id; s32 sync_fd_out}` returns a sync_file for the surface's last
     write, or -1 if idle.
3. **Plugin flow, per command buffer:**
   1. `-commit` collects the IOSurface textures it writes.
   2. Because metal2vulkan submits asynchronously, commit first registers a `PROMISE` on those surfaces. That matches
      Metal's guarantee that a reader issued after commit waits.
   3. The runtime's submission signals a binary semaphore, made exportable with
      `VkExportSemaphoreCreateInfo(SYNC_FD)`.
   4. On the submit thread, `vkGetSemaphoreFdKHR(SYNC_FD)` gives a fd, and `SURFACE_FENCE(RESOLVE, fd)` resolves the
      promise. This hook needs patch **P9** in the fork: a per-submission "external signal" callback that hands out
      a sync fd.
   5. If the submission fails, resolve with a signalled fence so readers never hang.
4. **Reads of foreign surfaces:** before the first submission that reads an IOSurface texture in a command buffer,
   `SURFACE_GET_FENCE` gives a fd, imported with `vkImportSemaphoreFdKHR(TEMPORARY, SYNC_FD)` as a wait semaphore.
   This covers surfaces written by other processes' GPU work, by JPEG/MDP/scaler (which already use the surface
   fences), or by the CPU (no fence, so -1).

### 4.3 Explicit fence objects

| Metal | on this driver |
|---|---|
| `MTLCommandBuffer` completed/scheduled handlers | metal2vulkan internal (no change) |
| `MTLFence`, `MTLEvent` (one device) | metal2vulkan internal (binary/timeline semaphores) |
| `MTLSharedEvent` in one process | timeline semaphore; `signaledValue`/`notifyListener` on the runtime's host waits |
| `MTLSharedEvent` across processes (`newSharedEventHandle`) | **not in M4**: MappleSurface ignores shared events today. Later: a km SW timeline (`/dev/pvr_sync` `PVR_SW_SYNC` create/inc) per event, passed as a Mach port by a new km-side object. GPU signals reach it through a sync fd plus a waiter thread. Q6 |
| `-[CAMetalDrawable present]` / `presentAfterMinimumDuration:` | CA's own work after the scheduled handler; implicit sync §4.2 |
| Android `sync_wait` / `sync_merge` (shim) | real implementations on km sync_files: `poll` and `SYNC_IOC_MERGE` (replacing the dup in `android_stubs.c:68`) |

**Effort:**
- km: 1–1.5 weeks for sync_file and SW timelines (KM-PORT.md), +2 days for the surface ioctls.
- MappleSurface: 2–3 days for the abstract fence and promises.
- User side: 3 days, plus 2 days for P9.

---

## 5. MapplePVRMetal.bundle

### 5.1 How iOS 16 Metal finds a device without AGX

The Mali port runs this chain on iOS 16.7 (`MappleGPU.cpp:1031`, `VMDevice.m:5`). MaliMetal and AdrenoMetal
document the same chain.

1. `MTLCreateSystemDefaultDevice` / `MTLCopyAllDevices` (Metal.framework) enumerate `IOAcceleratorES` services in
   the registry.
2. For each, it reads the **`MetalPluginName`** property, then loads `/System/Library/Extensions/<name>.bundle` with
   NSBundle.
3. It takes **`MetalPluginClassName`** and calls `[[cls alloc] initWithAcceleratorPort:(io_service_t)svc]`.
4. CoreAnimation (`CA::OGL::new_metal_context`) in backboardd and in every app with `CAMetalLayer` goes through
   the same call. If no device exists, CA uses its software renderer. This is how the devonn home screen draws
   today.

**Kernel side (km helper, `PVRKM.cpp`):**
- Publish `PVRAccelerator : IOAcceleratorES` as a child of the PVRKM service.
- **Only after the firmware boot succeeded**, so a broken GPU means software CA, not a hang.
- Properties: `MetalPluginName = "MapplePVRMetal"`, `MetalPluginClassName = "MPVRDevice"`, and optionally
  `PerformanceStatistics` (MappleGPU updates it; tools read it).
- `IOAcceleratorES` is defined in `MappleGPU.cpp:402`. Move the class definition into a shared file
  (`MappleAccelerator.cpp`) so the PVR build does not need the Mali driver.
- `newUserClient`: Metal and IOSurface sometimes open user-client types on the accelerator. Reuse
  `MappleGPUProbeClient`'s behaviour: log and accept a type that has no methods. The bundle talks to the GPU only
  through `/dev/dri/renderD128`.

**Bundle `Info.plist`** (as `mapple/gpu/mali/ios/Info.plist`):

```
CFBundleExecutable MapplePVRMetal   CFBundleIdentifier org.openmapple.MapplePVRMetal   CFBundlePackageType BNDL
CFBundleSupportedPlatforms [iPhoneOS]   MinimumOSVersion 16.0   NSPrincipalClass MPVRDevice
```

### 5.2 Layout

```
/System/Library/Extensions/MapplePVRMetal.bundle/
  Info.plist
  MapplePVRMetal              Mach-O: ObjC front end + Rust staticlib (metal2vulkan runtime + C ABI)
  libvulkan_pvr.dylib         §1 (loaded with dlopen by path from the bundle, passed to Instance::with_drivers)
  libandroid-compat.dylib, q.so
  android/                    ACOMPAT root: vendor/lib64/{hw/vulkan.mtk.so, hw/gralloc.rogue.so, mt6855/*}, system/lib64 stubs + libc++.so, build.prop
  MapplePVRMetal.clients      allow-list (process names), "*" = all
  MapplePVRMetal.publish      marker: absent = the plugin returns nil everywhere (kill switch without a kernel change)
shader cache: /private/var/db/mapple-pvr/{m2v,img}   (libufwriter's /data/vendor/.img redirected under the root)
```

**How it differs from MappleMTLDriver.bundle:**
- Mali compiles AIR → NIR into Gallium in-process with no foreign loader.
- MapplePVRMetal hosts three stacks: metal2vulkan (Rust), the ICD shim, and android-compat with the bionic ELF
  closure (~20 MB private copied segments + heap per process; DESIGN §2.4).
- So the per-process cost is high. **The allow-list starts as `backboardd` only.** Other processes get nil and
  render in software, which is the MaliMetal model.
- The bundle needs code signing off (already true) because the q linker makes executable pages out of copied
  segments.

### 5.3 Classes: what the bundle writes, what metal2vulkan provides

| Metal object | bundle class (ObjC) | backed by |
|---|---|---|
| device | `MPVRDevice : _MTLDevice <MTLDevice>` | `metal2vulkan_runtime::Device`. `_MTLDevice` (Metal.framework) gives libraries/functions, the family/feature-set tables and `_limits`. Reuse VMDevice's code: `_limits` writer by ivar type encoding (`VMDevice.m:287`), `featureProfile` choice, `registryID` from the accelerator port, `targetDeviceInfo` SPI non-NULL (`VMDevice.m:346`; backboardd crashes on NULL) |
| library/function | `_MTLDevice` loads the metallib; bundle passes AIR to metal2vulkan's translator | `metal2vulkan` crate (AIR → SPIR-V; P6 for SPIR-V 1.4) |
| buffer | `MPVRBuffer : _MTLObjectWithLabel <MTLBuffer>` | `Buffer` (blocks, `import_host_memory` for no-copy) |
| texture, incl. **IOSurface** | `MPVRTexture` (`-iosurface`, `-iosurfacePlane`, `-newTextureViewWithPixelFormat:`) | `Texture`, §2.1 for `iosurface:plane:` |
| queue / command buffer / encoders | `MPVRCommandQueue : _MTLCommandQueue`, `MPVRCommandBuffer : _MTLCommandBuffer`, render/compute/blit encoders | runtime `CommandQueue`, `CommandBuffer`, `RenderEncoder`, … + §4.2 commit hook |
| pipeline states, samplers, depth-stencil | `MPVR*State : _MTL*State` | runtime pipelines (P3/P4 render passes and variants) |
| shared event | `MPVRSharedEvent` | §4.3 |
| drawable | none: QuartzCore's `CAMetalDrawable` wraps our IOSurface texture | §2.1 |

**Front end: port, don't write from scratch.** metal2vulkan has no ObjC layer. AdrenoMetal's
`NativeBridgeMetalFrontend.mm` (~480 KB) and its Rust C ABI are exactly this layer over the same runtime. The C ABI
is `native_bridge_metal_open(loader, cache, registryID, missing)`, which takes a loader path; we would pass
`libvulkan_pvr.dylib`. MaliMetal reuses it with PanVK.

Plan:
1. Check the licence (Q8).
2. Vendor it under `mapple/gpu/powervr/metal/` (frontend `.mm`, `bridge/*.rs`).
3. Rebase its Rust side onto our fork's `METAL2VULKAN_FLOOR=vk11` API.
4. Add the §2.1 import and the §4.2 hooks.

If the licence forbids reuse, the bundle grows its own front end on VMDevice's skeleton: +3 weeks.

### 5.4 backboardd and CoreAnimation

1. Under the allow-list, backboardd's CA gets `MPVRDevice` and makes its command queue.
2. It builds pipelines from QuartzCore's metallib. `MTLPipelineLibraryBuilder` finds no precompiled match, so
   everything compiles from AIR through metal2vulkan → libufwriter/libusc in-process. That is slow, so:
   - reuse `VMLayer.m`'s `CA_DISABLE_GENERIC_SHADERS` debug-option switch (it avoids the multi-MB uber-shader);
   - keep the metal2vulkan pipeline cache persistent under `/private/var/db/mapple-pvr`.
3. CA renders the screen into the framebuffer IOSurfaces that MappleFramebuffer swaps by id. Those are
   `mapple_surface_create_physical` surfaces (panel memory). They take the §2.2 IOSURFACE import, with physically
   contiguous pages. MappleFramebuffer's K0c wait then blocks on the **PVR** fence through §4.2's abstract fence.
4. App surfaces arrive as IOSurfaces from the apps. backboardd samples them: same import, plus a wait on the writer's
   fence if the writer was a GPU client.
5. Failure policy: any error in `initWithAcceleratorPort:` returns nil, and CA stays in software. Examples:
   instance creation fails, the device is below the floor, the km returns an error, a fallback is still pending
   (P2–P7).
   - Device loss after start: the bundle logs, refuses new command buffers with
     `MTLCommandBufferErrorDeviceRemoved`, and lets backboardd restart (launchd), which then gets software CA if the
     km has unpublished the accelerator.

---

### 5.5 Community references (reported 25–29 Nov, not verified here)

- **andyleenz/pixel3-ios** (commits 01dc9944..25544db4) has the clearest public trail of iOS 16-era integration:
  - `MTLCreateSystemDefaultDevice` returns the GPU through a `BlueMetal.bundle` plug-in (AdrenoMetal → metal2vulkan
    → Turnip);
  - CARenderer and backboardd composite through Metal, with Metal on by default in apps;
  - they set **`CA_DISABLE_DETACHED=1`**, worth trying in backboardd at M6c next to `CA_DISABLE_GENERIC_SHADERS`.
- **UniXNU/AdrenoMetal:**
  - the bundle search order is `/System/Library/Extensions`, then `/Library/GPUBundles`;
  - IOSurface rows are 16-byte aligned, a data point for Q1's pitch question;
  - they pin their own metal2vulkan fork.
- **Dracen-W/MaliMetal** (24–25 Nov) fixed iOS 16.7's private `_MTLLibrary` SPI and selectors. We are on 16.7, so
  take those fixes into the M6b front end and cite them.
- **Linux references for the §1 bridge.** Nobody runs PowerVR or libhybris on XNU yet, but:
  - **tanzanite-halium** runs Mali-G57 Vulkan 1.1 through a libhybris ICD bridge, the closest analogue to §1;
  - **xiaomi-redmi-9a-linux** runs a PowerVR HWC/DRI2 stack through libhybris, a reference for §3 gralloc handling.

## 6. Milestones, effort, km dependencies

| # | milestone | user-side effort | km / kernel dependency |
|---|---|---|---|
| M4a | ICD shim, loaderless + loader-compatible; host probe on `mock`; vulkaninfo on the phone | 4–5 d | M3: CONNECT, device info, heaps (vkEnumeratePhysicalDevices) |
| M4b | IOSurface ↔ VkImage: `MAPPLE_PVR_IOSURFACE_FD`, import in place, IOSurface clear/readback test | 3–4 d | dma-buf fd type + PMR import/export (1 wk), IOSurface PMR factory (3 d), `MAPPLE_PVR_MMAP` on dma-bufs |
| M4c | fences: shim `sync_wait`/`sync_merge`, SYNC_FD semaphores, surface fence attach/get, promises; fork P9 | 5 d | sync_file + SW timelines (1–1.5 wk), surface ioctls (2 d), MappleSurface abstract fence (2–3 d, MappleSurface owner) |
| M4d | gralloc.rogue loaded, libdmabufheap/libion stand-ins, AHB_*; `eglInitialize` passes; pbuffer clear | 1 wk + 3 d | `MAPPLE_PVR_DMABUF_INFO`, `DMABUF_SURFACE` (+ `mapple_surface_create_memory`), RGXTDM transfer contexts working |
| M4e | shim VK_KHR_swapchain on ANB (vkcube on a CAMetalLayer) | 4–5 d | as M4c/M4d |
| M5 | first triangle/compute; measure linear formats, pitch alignment, coherency (Q1, Q2) | 1 wk | firmware kicks (RGXKICK TA/3D/CDM) |
| M6a | fork P2–P8 (P8: drop the presenting floor) | 4.5–6 wk (MAPPLE.md) | none beyond M5 |
| M6b | bundle: front end port (or write), `PVRAccelerator : IOAcceleratorES` publication, allow-list | 2–3 wk port (+3 wk if written) | `PVRAccelerator` in PVRKM.cpp + shared IOAcceleratorES (1–2 d) |
| M6c | backboardd composition, display fence path, shader cache | 1–1.5 wk | K0c display wait on PVR fences |

- **M4 total (user):** about 3.5–4 weeks, versus 2–3 weeks in DESIGN §5. The difference is gralloc/EGL and the
  fork's P9.
- **km work M4 adds:** about 3–3.5 weeks, of which ~2.5 weeks are already counted in KM-PORT.md (dma-buf,
  native fences).
- **Critical path to a GPU-composited home screen:** km firmware boot → M3 → M4a → M4b → M4c → M5 → M6a ∥ M6b → M6c.
  M4d and M4e come off the critical path.

## 7. Open questions

1. **Q1.** Does `vulkan.mtk.so` give LINEAR + COLOR_ATTACHMENT + SAMPLED for dma-buf images in CA's formats, and
   what row-pitch alignment does it need? That sets MappleSurface's bytes-per-row mask and decides in-place versus
   copy.
2. **Q2.** Is the BXM IO-coherent on MT6855? If not, the km's IOSurface factory must drive MappleSurface's
   `cpuDirty`/`gpuDirty` maintenance at kick and at fence signal.
3. **Q3.** Does gralloc.rogue.so accept imports of handles it did not allocate (IOSurface → AHB direction)? If not,
   that direction stays unsupported. Nothing on the Metal path needs it.
4. **Q4.** Do `RGXTDMCreateTransferContext` and the FBC paths in gralloc.rogue work without MediaTek's gpud/ged? Keep
   FBC off with `mtk_usage_alloc_no_fbc` and an AppHint.
5. **Q5.** Promise latency: metal2vulkan submits on its own thread, so a promise may be outstanding for several ms.
   Check that backboardd's frame pacing tolerates it, and whether commit should submit synchronously for command
   buffers that write a drawable.
6. **Q6.** Cross-process `MTLSharedEvent`: is it needed by anything in backboardd or SpringBoard on iOS 16? Find
   out by logging the IOSurface shared-event selectors MappleSurface already ignores.
7. **Q7.** Per-process memory of the closure: measure in backboardd before widening the allow-list. A shared,
   read-only mapping of text segments would need the q linker to map instead of copy where alignment allows.
8. **Q8.** The licence of UniXNU/AdrenoMetal's front end, and how far it has diverged from our fork's runtime API.
9. **Q9.** Does Vulkan-Loader build for iOS unpatched? This matters only for tools; the bundle is loaderless.
10. **Q10.** Exact `IOAcceleratorES` behaviour when two such services exist (Mali and PVR never coexist on one SoC,
    but the shared class must not double-publish), and whether iOS 16's Metal asks the service for anything beyond
    the two plugin properties. The Mali port suggests not.
11. **Q11 (risk).** metal2vulkan refuses devices without `bufferDeviceAddress` and `shaderInt64`.
    `VK_KHR_buffer_device_address` is on the vendor's string list. `shaderInt64` stays unknown until the device can
    be queried (M3/M5). Without it, the device is refused outright unless the fork adds a fallback.
12. **Q12.** Upstream metal2vulkan PR #20 (merged 24 Nov) adds a write-combined Shared memory class for hosts
    without cached device memory. Whether our path needs it depends on the memory types the PVR heaps report
    through the km (M5). pixel3-ios reports write-combined BO pages 15–20× faster on Adreno, so prefer WC for
    CPU-written, GPU-read memory if the driver offers both.
