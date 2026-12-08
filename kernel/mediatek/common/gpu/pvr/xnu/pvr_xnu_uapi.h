/*
 * pvrsrvkm on XNU: the user interface of /dev/dri/renderD128 and /dev/pvr_sync.
 * Shared by the kernel and by user space (android-compat's `xnu` device backend); plain C99, no DDK types.
 *
 * Request numbers are XNU (BSD) ioctl encodings. For the Linux _IOWR requests (DRM_IOCTL_VERSION 0xc0406400,
 * DRM_IOCTL_SET_VERSION 0xc0106407, DRM_IOCTL_PVR_SRVKM_CMD 0xc0206440, PVR_SW_SYNC_IOC_CREATE_FENCE 0xc0305700)
 * and _IO requests (PVR_SYNC_IOC_FORCE_SW_ONLY 0x20005705 BSD / 0x5705 Linux, see below) the numbers are the
 * same or translated trivially; Linux _IOW/_IOR swap their direction bits relative to BSD, so the user side
 * rewrites these before calling ioctl(2):
 *     Linux 0x40205704 PVR_SYNC_IOC_RENAME (_IOW)  -> BSD 0x80205704
 *     Linux 0x80085701 PVR_SW_SYNC_IOC_INC (_IOR)  -> BSD 0x40085701
 *     Linux 0x00005705 PVR_SYNC_IOC_FORCE_SW_ONLY  -> BSD 0x20005705 (BSD _IO sets IOC_VOID)
 * The kernel also accepts the Linux numbers where XNU's generic ioctl code can carry them (the _IO one).
 *
 * Interface agreed with android-compat: mapple/gpu/android-compat/DEVICE-INTERFACE.md (clone nodes: one services
 * connection per open; BSD encodings below; mmap through MAPPLE_PVR_MMAP because XNU refuses mmap(2) on
 * character devices).
 *
 * MAPPLE_PVR_MMAP with fd == -1 maps the PMR whose handle is offset >> the explicit
 * client page shift in `pad` (12 or 14). A zero field preserves the legacy native-page
 * encoding. The Android compatibility layer reads kern.mapple_pvr_guest_page_shift;
 * native VM and backing allocations remain 16 KiB even for a 4 KiB guest model.
 * fd >= 0 (dma-buf) is not supported yet (ENOTSUP). Mappings are also released on close.
 */
#ifndef PVR_XNU_UAPI_H
#define PVR_XNU_UAPI_H

#include <stdint.h>
#include <sys/ioccom.h>

/* struct drm_version on LP64 Linux: 64 bytes */
struct pvr_xnu_drm_version {
	int32_t version_major;
	int32_t version_minor;
	int32_t version_patchlevel;
	int32_t pad;
	uint64_t name_len;
	uint64_t name;          /* user pointer */
	uint64_t date_len;
	uint64_t date;
	uint64_t desc_len;
	uint64_t desc;
};
struct pvr_xnu_drm_set_version {
	int32_t drm_di_major;
	int32_t drm_di_minor;
	int32_t drm_dd_major;
	int32_t drm_dd_minor;
};
/* struct drm_pvr_srvkm_cmd (include/drm/pvr_drm.h) */
struct pvr_xnu_srvkm_cmd {
	uint32_t bridge_id;
	uint32_t bridge_func_id;
	uint64_t in_data_ptr;
	uint64_t out_data_ptr;
	uint32_t in_data_size;
	uint32_t out_data_size;
};
struct mapple_pvr_mmap {
	int32_t fd;             /* in: -1 = PMR of this connection at `offset`; else a dma-buf fd */
	uint32_t prot;          /* in: PROT_READ 1 | PROT_WRITE 2 */
	uint32_t flags;         /* in: Linux MAP_SHARED 0x01 / MAP_PRIVATE 0x02 / MAP_FIXED 0x10 */
	uint32_t pad;          /* client page shift: 12 or 14; zero is the legacy encoding */
	uint64_t offset;        /* in: PMR handle shifted by the client page unit, or dma-buf offset */
	uint64_t length;        /* in: logical bytes; authenticated backing maps whole native pages */
	uint64_t addr;          /* in: hint, or the exact address with MAP_FIXED; out: mapped address */
};
struct mapple_pvr_munmap {
	uint64_t addr;
	uint64_t length;
};
#define MAPPLE_PVR_MAP_FIXED 0x10

/* Exports the whole retained IOSurface allocation, including all its planes. */
struct mapple_pvr_iosurface_fd {
	uint32_t surface_id;
	uint32_t plane;        /* reserved: zero; texture plane offsets are within this allocation */
	int32_t fd;
	uint32_t flags;        /* reserved: zero */
};
#define MAPPLE_PVR_IOSURFACE_FD _IOWR('d', 0x43, struct mapple_pvr_iosurface_fd)
struct mapple_pvr_shared_caps {
	uint32_t version;
	uint32_t features;
};
#define MAPPLE_PVR_SHARED_IMPORT 1u
#define MAPPLE_PVR_SHARED_CAPS _IOR('d', 0x44, struct mapple_pvr_shared_caps)

/* One producer promise per render-node fd. BEGIN waits for prior producers and
 * publishes a pending promise before commit returns. SEAL captures this process's
 * already-submitted hardware fences, before delivering Metal's scheduled handlers.
 * Closing an unsealed fd also captures; it never signals unfinished GPU work. */
#define MAPPLE_PVR_SURFACE_MAX 128
struct mapple_pvr_surface_begin {
	uint32_t count;
	uint32_t flags; /* zero */
	uint32_t ids[MAPPLE_PVR_SURFACE_MAX];
};
#define MAPPLE_PVR_SURFACE_BEGIN _IOW('d', 0x45, struct mapple_pvr_surface_begin)
#define MAPPLE_PVR_SURFACE_SEAL _IO('d', 0x46)
#define MAPPLE_PVR_SURFACE_SYNC 2u
/* Publish Metal discovery only after the actual firmware has initialized. */
#define MAPPLE_PVR_METAL_PUBLISH _IO('d', 0x47)

/* Retain only the calling task's page-aligned mapped memory. No physical address is accepted.
 * READ_ONLY pins readable pages without requiring CPU write access and forbids GPU writes. */
struct mapple_pvr_user_memory_fd {
    uint64_t address;
    uint64_t length;
    uint32_t flags;
    int32_t fd;
};
#define MAPPLE_PVR_USER_READ_ONLY 1u
#define MAPPLE_PVR_USER_MEMORY_FD _IOWR('d', 0x48, struct mapple_pvr_user_memory_fd)
#define MAPPLE_PVR_USER_MEMORY_IMPORT 4u
/* GPU work of the caller's that wrote these IOSurfaces (ids as for SURFACE_BEGIN, flags zero) has completed: each
 * surface's seed moves, as an IOSurfaceUnlock after a write lock moves it, so readers that copy a surface into
 * an image of their own copy it again. Never waits. */
#define MAPPLE_PVR_SURFACE_WRITTEN_CAP 8u
#define MAPPLE_PVR_SURFACE_WRITTEN _IOW('d', 0x4a, struct mapple_pvr_surface_begin)

/* Explicit cache ownership for retained host pages: before device access, or after completion. */
struct mapple_pvr_user_memory_sync { int32_t fd; uint32_t after; };
#define MAPPLE_PVR_USER_MEMORY_SYNC _IOW('d', 0x49, struct mapple_pvr_user_memory_sync)

#define PVR_XNU_DRM_IOCTL_VERSION       _IOWR('d', 0x00, struct pvr_xnu_drm_version)      /* 0xc0406400 */
#define PVR_XNU_DRM_IOCTL_SET_VERSION   _IOWR('d', 0x07, struct pvr_xnu_drm_set_version)  /* 0xc0106407 */
#define PVR_XNU_DRM_IOCTL_SRVKM_CMD     _IOWR('d', 0x40, struct pvr_xnu_srvkm_cmd)        /* 0xc0206440 */
#define MAPPLE_PVR_MMAP                 _IOWR('d', 0x41, struct mapple_pvr_mmap)          /* 0xc0286441 */
#define MAPPLE_PVR_MUNMAP               _IOW('d', 0x42, struct mapple_pvr_munmap)         /* 0x80106442 */

/* /dev/pvr_sync ('W'), BSD encodings */
struct pvr_xnu_sync_rename {
	char name[32];
};
struct pvr_xnu_sw_create_fence {
	char name[32];
	int32_t fence;          /* out: fence fd */
	uint32_t pad;
	uint64_t sync_pt_idx;   /* out */
};
struct pvr_xnu_sw_timeline_advance {
	uint64_t sync_pt_idx;   /* out */
};
#define PVR_XNU_SW_SYNC_IOC_CREATE_FENCE _IOWR('W', 0, struct pvr_xnu_sw_create_fence)    /* 0xc0305700 */
#define PVR_XNU_SW_SYNC_IOC_INC          _IOR('W', 1, struct pvr_xnu_sw_timeline_advance) /* 0x40085701 */
#define PVR_XNU_SYNC_IOC_RENAME          _IOW('W', 4, struct pvr_xnu_sync_rename)         /* 0x80205704 */
#define PVR_XNU_SYNC_IOC_FORCE_SW_ONLY   _IO('W', 5)                                      /* 0x20005705 */
#define PVR_XNU_SYNC_IOC_FORCE_SW_ONLY_LINUX 0x00005705u

#endif /* PVR_XNU_UAPI_H */
