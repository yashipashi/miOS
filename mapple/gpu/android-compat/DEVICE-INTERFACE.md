# PowerVR device interface between android-compat (user) and the XNU pvrsrvkm port (kernel)

This is a proposal from the android-compat side for the km port in `kernel/mediatek/common/gpu/pvr/`. The km
helper owns the kernel half. Anything here that the km side changes should come back into this file, and
`bridge/devices.c` (the `xnu` backend) follows it. Status: **proposed**, 25 Nov 2026.

The vendor userland (libsrv_um 1.15@6133110) is unmodified. It issues Linux system calls with Linux constants.
android-compat sits in the middle and translates.

## 1. Device nodes

| node | role | notes |
|---|---|---|
| `/dev/dri/renderD128` | services connection: DRM handshake + `DRM_IOCTL_PVR_SRVKM_CMD` | libsrv_um scans renderD128 upward, then `/dev/dri/card%d` |
| `/dev/pvr_sync` | `PVR_SYNC_IOC_*` + SW timelines | |

**One connection per open.** XNU's `cdevsw` `d_ioctl(dev, cmd, data, fflag, proc)` gets no per-open-file
context, but the DDK keeps a connection per open file (Linux `drm_file`). Proposal: create the render node with
`devfs_make_node_clone()`. Each `open()` then gets its own minor number, which the km uses as the connection key;
`d_close` on that minor tears the connection down. Keying on the pid would break when a process opens the node
twice, which libsrv_um does: it probes once in `PVRSRVGetCacheCoherencySupport` and connects again later.

## 2. ioctl numbers: Linux encoding vs BSD encoding

The two encodings put the direction bits differently:
- Linux: `_IOC_WRITE` = bit 30, `_IOC_READ` = bit 31, `_IO` = 0.
- BSD/XNU: `IOC_IN` (copy in) = bit 31, `IOC_OUT` (copy out) = bit 30, `IOC_VOID` = bit 29.

Size (13 bits on BSD), type and number fields are compatible for sizes under 8 KiB. So:
- **`_IOWR` numbers are identical** on both sides (`0xC0......`).
- `_IOW` and `_IOR` have bits 30 and 31 swapped.
- Linux `_IO` (no direction bits) becomes BSD `_IO`, which sets `IOC_VOID`.

android-compat's `xnu` backend rewrites every request number this way before calling `ioctl(2)`. **The km defines
its ioctls with the normal BSD `_IOW`/`_IOR`/`_IOWR` macros, using the same type and number and the same
structures as Linux.** The syscall layer then does the copyin and copyout. Pointers *inside* those structures
are user addresses that the km copies itself, exactly as on Linux (`drm_version.name/date/desc`,
`drm_pvr_srvkm_cmd.in_data_ptr/out_data_ptr`).

| request (as libsrv_um issues it) | Linux | km defines (BSD) | struct |
|---|---|---|---|
| DRM_IOCTL_VERSION | 0xC0406400 | `_IOWR('d', 0x00, struct drm_version)` = 0xC0406400 | 64 bytes, LP64 |
| DRM_IOCTL_SET_VERSION | 0xC0106407 | `_IOWR('d', 0x07, struct drm_set_version)` = 0xC0106407 | 4 × int |
| DRM_IOCTL_PVR_SRVKM_CMD | 0xC0206440 | `_IOWR('d', 0x40, struct drm_pvr_srvkm_cmd)` = 0xC0206440 | DDK `pvr_drm.h` |
| PVR_SYNC_IOC_RENAME | 0x40205704 (`_IOW`) | `_IOW('W', 4, struct pvr_sync_rename_ioctl_data)` = 0x80205704 | char[32] |
| PVR_SYNC_IOC_FORCE_SW_ONLY | 0x00005705 (`_IO`) | `_IO('W', 5)` = 0x20005705 | none |
| PVR_SW_SYNC create fence | 0xC0305700 | `_IOWR('W', 0, ...)` = 0xC0305700 | `linux_sw_sync.h` |
| PVR_SW_SYNC inc | 0x80085701 (`_IOR`) | `_IOR('W', 1, ...)` = 0x40085701 | `linux_sw_sync.h` |
| sync_file `SYNC_IOC_MERGE` / `SYNC_IOC_FILE_INFO` (on the fence fd) | `_IOWR('>', 3/4, ...)` | same numbers | `<linux/sync_file.h>` |

## 3. mmap: XNU cannot map a character device, so use an ioctl

XNU's `mmap()` returns ENODEV for VCHR vnodes (`bsd/kern/kern_mman.c:546`) and EINVAL for non-vnode fds, which
covers dma-buf and sync fileglobs. The vendor code maps:
- (a) PMRs, through the render node at the "mmap offset" the MM bridge hands out;
- (b) dma-buf fds it imported or exported.

android-compat intercepts both `mmap` calls and turns them into one ioctl on the render node:

```c
/* BSD: _IOWR('d', 0x41, struct mapple_pvr_mmap) = 0xC0286441 */
struct mapple_pvr_mmap {
	int32_t  fd;      /* in: -1 = PMR of this connection at `offset`; else a dma-buf fd to map */
	uint32_t prot;    /* in: PROT_READ|PROT_WRITE (same values on Linux and Darwin) */
	uint32_t flags;   /* in: Linux MAP_SHARED 0x01 / MAP_PRIVATE 0x02 / MAP_FIXED 0x10 */
	uint32_t pad;
	uint64_t offset;  /* in: PMR mmap offset (fd == -1) or offset into the dma-buf */
	uint64_t length;  /* in: bytes */
	uint64_t addr;    /* in: address hint, or the exact address with MAP_FIXED; out: mapped address */
};
/* BSD: _IOW('d', 0x42, struct mapple_pvr_munmap) = 0x80106442 */
struct mapple_pvr_munmap { uint64_t addr, length; };
```

The km maps into the calling task: `IOMemoryDescriptor` → `createMappingInTask(current_task(), ...)`, or
`mach_vm_map` of the PMR's pages. It returns the address and keeps the mapping object. android-compat remembers
the ranges it got this way. When the vendor code `munmap()`s such a range, android-compat sends
`MAPPLE_PVR_MUNMAP`, and the km releases its mapping object and unmaps.

**Page size.** XNU user mappings are 16 KiB granular; DDK PMRs are 4 KiB pages
(`PMR_GetLog2Contiguity` = 12). So:
- The km should report `OSGetPageShift()` = 14.
- CPU-mappable PMRs must be allocated in 16 KiB multiples, with the offset of a sub-allocation inside its
  16 KiB page kept.
- The DDK's `DevmemCPUMapCheckImportProperties` already requires CPU-mappable imports to be OS-page-sized and
  aligned once the OS page size is 16 KiB.
- android-compat passes `length` through unchanged and lets the km round. libsrv_um aligns to
  `getpagesize()` (16384 on XNU) itself.

## 4. File descriptors the km creates

The km creates dma-buf fds (DMABUF bridge export) and sync_file fds (fences out of RGXKICK and SYNC). In XNU they
are fileglobs with km-owned `fileops`. The userland needs, on them:
- `close`, `dup`;
- `poll`/`select` (`fo_select`; sync_file readable = signalled);
- the sync_file ioctls on the fd itself (`fo_ioctl`, encoding as in §2);
- mmap of dma-bufs through §3.

`fstat` should report `S_IFCHR`, so that android-compat routes `mmap` to §3 rather than to the filesystem.

## 5. Order of bring-up (what android-compat calls first)

1. `open("/dev/dri/renderD128")`.
2. `DRM_IOCTL_VERSION`; name must be "pvr".
3. `DRM_IOCTL_SET_VERSION`.
4. `PVR_SRVKM_CMD` SRVCORE/CONNECT: in 16 bytes, out 17 bytes. The client sends `BuildOptions 0x80000010`
   (KM mask = 0x0010, `SUPPORT_RGX` only), `DDKBuild 6133110`, `DDKVersion 0x0001000F`, `Flags 0x20`. The firmware
   boots on that first open unless `SUPPORT_FWLOAD_ON_PROBE`.
5. Then, as on Linux: the SRVCORE info page (`ACQUIREINFOPAGE`, a PMR mapping through §3), MM heaps, RGX device
   info, sync prims.

android-compat's `mock` backend reproduces steps 1-4 on macOS and logs every later call, so the user-space side
can be checked without the phone.

## 6. Proposed additions for M4 (IOSurface ↔ dma-buf), 29 Nov

This section comes from [M4-WSI-PLUGIN.md](M4-WSI-PLUGIN.md) §3, where the reasons are. Status: proposed;
the km side decides. All three are render-node ioctls in BSD `_IOWR` encoding, numbered after `MAPPLE_PVR_MUNMAP`
(0x42):

| ioctl | number | in → out | use |
|---|---|---|---|
| `MAPPLE_PVR_IOSURFACE_FD` | `_IOWR('d', 0x43, {u32 surface_id; u32 plane; s32 fd_out; u32 flags})` | IOSurface id → new dma-buf fd over its pages | CAMetalLayer drawables and any IOSurface-backed MTLTexture into Vulkan through `VK_EXT_external_memory_dma_buf`. The caller must be allowed to look the surface up, as with `IOSurfaceLookup`. |
| `MAPPLE_PVR_DMABUF_INFO` | `_IOWR('d', 0x44, {s32 fd; u32 kind; u32 surface_id; u32 plane; u64 size})` | fd → kind (PMR or IOSurface), surface, size | finding the IOSurface behind a gralloc buffer |
| `MAPPLE_PVR_DMABUF_SURFACE` | `_IOWR('d', 0x45, {s32 fd; u32 width, height, bytes_per_row, pixel_format; u32 surface_id_out})` | PMR dma-buf → formatted IOSurface over the same pages | gralloc and swapchain buffers handed to CoreAnimation |

On the km side, the dma-buf fd type gets a second backing: a PMR factory over an IOSurface's memory descriptor
(`physmem_iosurface`). android-compat's `xnu` backend needs no change for these; the ICD shim and the plugin call
them directly.
