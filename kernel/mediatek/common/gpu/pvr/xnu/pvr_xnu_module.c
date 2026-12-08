/*
 * pvrsrvkm on XNU: the driver itself. The counterpart of the Linux env's module_common.c (driver and device
 * init, open/release), pvr_drm.c (the DRM identity and ioctl table) and pvr_bridge_k.c (the bridge ioctl and
 * mmap). Called by the kernel glue (pvr_xnu_kern.c: cdevsw for /dev/dri/renderD128 and /dev/pvr_sync) and by
 * the host harness, with kernel copies of the ioctl arguments.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "allocmem.h"
#include "osfunc.h"
#include "pvrsrv.h"
#include "srvkm.h"
#include "srvcore.h"
#include "connection_server.h"
#include "handle.h"
#include "pmr.h"
#include "pvr_bridge.h"
#include "rgx_bridge.h"
#include "common_mm_bridge.h"
#include "pvrversion.h"
#include "rgx_options.h"
#include "km_apphint.h"
#include "pvr_sync.h"
#include "mmu_common.h"
#include "srvinit.h"
#include "sync_checkpoint.h"
#include "sync.h"
#include "mmu_common.h"
#include "rgx_memallocflags.h"

#include "pvr_xnu.h"
#include "pvr_xnu_mmap.h"
#include "rgxdevice.h"
#include "sofunc_rgx.h"
#include "env_connection_xnu.h"

/* The client (libsrv_um 1.15@6133110) sends ClientBuildOptions 0x80000010: SUPPORT_RGX only among the km bits. */
#if (RGX_BUILD_OPTIONS_KM & 0xFFFF) != 0x0010
#error "pvrsrvkm XNU build options must be exactly SUPPORT_RGX (0x10) to match the stock userland"
#endif

/* errno values (XNU and the macOS host agree) */
#define X_EPERM     1
#define X_ENOENT    2
#define X_EINTR     4
#define X_ENOMEM    12
#define X_EFAULT    14
#define X_EBUSY     16
#define X_ENODEV    19
#define X_EINVAL    22
#define X_ENOTTY    25
#define X_EAGAIN    35
#define X_ENOTSUP   45
#define X_ETIMEDOUT 60

#define PVR_DRM_DRIVER_DESC "Imagination Technologies PVR DRM"
#define PVR_DRM_DRIVER_DATE "20170530"
#define DRM_IF_MAJOR 1
#define DRM_IF_MINOR 4

struct pvr_xnu_file {
	CONNECTION_DATA *psConnection;
	void *lock;                     /* protects maps */
	PVR_XNU_MMAP_REQ *maps;
	void *surface_producer;
};
static int surface_producer_begin(void **, struct mapple_pvr_surface_begin *);
static int surface_producer_seal(void *);
static void surface_producer_close(void *);

static PVRSRV_DEVICE_NODE *g_psDeviceNode;
static void *g_hDeviceInitLock;
static int g_bSkipFWBoot;
IMG_UINT32 g_ui32PVRXnuTrace;
void PVRXnuSetTrace(int on)
{
	g_ui32PVRXnuTrace = on ? 1 : 0;
}

/*
 * Connect-only mode: the UM structure-alignment list is written into FW memory by the firmware when it boots
 * (rgxfwutils.c RGXFWSetupAlignChecks), so without firmware there is nothing to check the client against. Accept
 * and say so once; with the firmware running the DDK's own RGXAlignmentCheck is used.
 */
static PVRSRV_ERROR
XnuAlignmentCheckConnectOnly(PVRSRV_DEVICE_NODE *psDevNode, IMG_UINT32 ui32AlignChecksSize,
    IMG_UINT32 aui32AlignChecks[])
{
	static int said;
	PVR_UNREFERENCED_PARAMETER(psDevNode);
	PVR_UNREFERENCED_PARAMETER(aui32AlignChecks);
	if (!said++) {
		PVRXnuLogf("PVRKM: connect-only: alignment check of %u client structures skipped (no firmware)",
		    ui32AlignChecksSize);
	}
	return PVRSRV_OK;
}

/* Linux returns negative errnos from here; callers in this file negate. */
int PVRSRVToNativeError(PVRSRV_ERROR e)
{
	switch (e) {
	case PVRSRV_OK: return 0;
	case PVRSRV_ERROR_OUT_OF_MEMORY: return -X_ENOMEM;
	case PVRSRV_ERROR_INVALID_PARAMS: return -X_EINVAL;
	case PVRSRV_ERROR_BRIDGE_EFAULT: return -X_EFAULT;
	case PVRSRV_ERROR_BRIDGE_EINVAL: return -X_EINVAL;
	case PVRSRV_ERROR_BRIDGE_ENOMEM: return -X_ENOMEM;
	case PVRSRV_ERROR_BRIDGE_ENOTTY: return -X_ENOTTY;
	case PVRSRV_ERROR_BRIDGE_EPERM: return -X_EPERM;
	case PVRSRV_ERROR_RETRY: return -X_EAGAIN;
	case PVRSRV_ERROR_TIMEOUT: return -X_ETIMEDOUT;
	case PVRSRV_ERROR_INTERRUPTED: return -X_EINTR;
	case PVRSRV_ERROR_NOT_SUPPORTED: return -X_ENOTSUP;
	case PVRSRV_ERROR_NOT_FOUND: return -X_ENOENT;
	case PVRSRV_ERROR_DEVICE_POWER_CHANGE_DENIED: return -X_EBUSY;
	default: return -X_EFAULT;
	}
}

/* ------------------------------------------------------------------ platform bridges (pvr_bridge_k.c) */

PVRSRV_ERROR InitDMABUFBridge(void);
PVRSRV_ERROR DeinitDMABUFBridge(void);

PVRSRV_ERROR OSPlatformBridgeInit(void)
{
	PVRSRV_ERROR eError = InitDMABUFBridge();
	PVR_LOG_IF_ERROR(eError, "InitDMABUFBridge");
	return PVRSRV_OK;
}

PVRSRV_ERROR OSPlatformBridgeDeInit(void)
{
	return DeinitDMABUFBridge();
}

/* ------------------------------------------------------------------ driver and device */

/*
 * Linux: PVRSRVDriverInit (module_common.c) + the DRM load (pvr_drm.c: PVRSRVCommonDeviceCreate,
 * PVRSRVDeviceInit). The firmware is booted on the first open (PVRSRVCommonDeviceInitialise), as on Linux
 * without SUPPORT_FWLOAD_ON_PROBE. skip_fw_boot: open connections without booting (host tests, and a phone
 * whose GPU cannot write to DRAM yet: CONNECT and the bridges that need no firmware still work).
 */
int PVRXnuDriverInit(int skip_fw_boot)
{
	PVRSRV_ERROR eError;
	struct pxk_platform plat;

#if !defined(PVR_XNU_HOST)
	if (skip_fw_boot) return X_ENOTSUP;
#endif
	eError = PVRXnuOSFuncInit();
	if (eError != PVRSRV_OK) {
		return X_ENOMEM;
	}
	g_bSkipFWBoot = skip_fw_boot;
	g_hDeviceInitLock = pxk_mutex_alloc();
	if (g_hDeviceInitLock == NULL) {
		return X_ENOMEM;
	}
#if defined(SUPPORT_NATIVE_FENCE_SYNC)
	if (pvr_sync_register_functions() != PVRSRV_OK || pvr_sync_init() != 0) {
		pxk_mutex_free(g_hDeviceInitLock);
		g_hDeviceInitLock = NULL;
		return X_EPERM;
	}
#endif
	eError = PVRSRVCommonDriverInit();
	if (eError != PVRSRV_OK) {
		PVRXnuLogf("PVRKM: PVRSRVCommonDriverInit failed: %s", PVRSRVGetErrorString(eError));
		goto failed_common_init;
	}
	(void)pvr_apphint_init();

	if (pxk_platform_get(&plat) != 0) {
		goto failed_device_create;
	}
	eError = PVRSRVCommonDeviceCreate(plat.os_device, 0, &g_psDeviceNode);
	if (eError != PVRSRV_OK) {
		PVRXnuLogf("PVRKM: PVRSRVCommonDeviceCreate failed: %s", PVRSRVGetErrorString(eError));
		goto failed_device_create;
	}
#if defined(SUPPORT_NATIVE_FENCE_SYNC)
	eError = pvr_sync_device_init(plat.os_device);
	if (eError != PVRSRV_OK) {
		PVRXnuLogf("PVRKM: native fence notification init failed: %s", PVRSRVGetErrorString(eError));
		PVRSRVCommonDeviceDestroy(g_psDeviceNode);
		g_psDeviceNode = NULL;
		goto failed_device_create;
	}
#endif
	if (skip_fw_boot) {
		g_psDeviceNode->pfnAlignmentCheck = XnuAlignmentCheckConnectOnly;
	}
	(void)pvr_apphint_device_register(g_psDeviceNode);
	PVRXnuLogf("PVRKM: services %u.%u@%u up, device created (state %d)%s", PVRVERSION_MAJ, PVRVERSION_MIN,
	    PVRVERSION_BUILD, (int)g_psDeviceNode->eDevState, skip_fw_boot ? ", firmware boot skipped" : "");
	return 0;

failed_device_create:
	pvr_apphint_deinit();
	PVRSRVCommonDriverDeInit();
failed_common_init:
#if defined(SUPPORT_NATIVE_FENCE_SYNC)
	pvr_sync_deinit();
#endif
	pxk_mutex_free(g_hDeviceInitLock);
	g_hDeviceInitLock = NULL;
	return X_ENODEV;
}

void PVRXnuDriverDeinit(void)
{
	if (g_psDeviceNode) {
#if defined(SUPPORT_NATIVE_FENCE_SYNC)
		pvr_sync_device_deinit(g_psDeviceNode->pvDevice);
#endif
		pvr_apphint_device_unregister(g_psDeviceNode);
		PVRSRVCommonDeviceDestroy(g_psDeviceNode);
		g_psDeviceNode = NULL;
	}
	pvr_apphint_deinit();
	PVRSRVCommonDriverDeInit();
#if defined(SUPPORT_NATIVE_FENCE_SYNC)
	pvr_sync_deinit();
#endif
	pxk_mutex_free(g_hDeviceInitLock);
	g_hDeviceInitLock = NULL;
}

/* Linux PVRSRVDeviceOpen */
int PVRXnuOpen(void **file_priv)
{
	PVRSRV_DATA *psPVRSRVData = PVRSRVGetPVRSRVData();
	ENV_CONNECTION_PRIVATE_DATA sPrivData;
	struct pvr_xnu_file *f;
	void *pvConnectionData;
	PVRSRV_ERROR eError;

	if (psPVRSRVData == NULL || g_psDeviceNode == NULL) {
		return X_ENODEV;
	}
	pxk_mutex_lock(g_hDeviceInitLock);
	if (g_psDeviceNode->eDevState == PVRSRV_DEVICE_STATE_BAD) {
		pxk_mutex_unlock(g_hDeviceInitLock);
		return X_ENODEV;
	}
	if (g_psDeviceNode->eDevState == PVRSRV_DEVICE_STATE_INIT && g_bSkipFWBoot &&
	    g_psDeviceNode->hConnectionsLock == NULL) {
		/* Connect-only mode: the first step of PVRSRVCommonDeviceInitialise (the connection list), nothing
		 * that touches the GPU. Bridges that need the firmware fail; CONNECT and memory bridges work. */
		dllist_init(&g_psDeviceNode->sConnections);
		if (OSLockCreate(&g_psDeviceNode->hConnectionsLock) != PVRSRV_OK) {
			pxk_mutex_unlock(g_hDeviceInitLock);
			return X_ENOMEM;
		}
	}
	if (g_psDeviceNode->eDevState == PVRSRV_DEVICE_STATE_INIT && !g_bSkipFWBoot) {
		eError = PVRSRVCommonDeviceInitialise(g_psDeviceNode);
		if (eError != PVRSRV_OK) {
			PVRXnuLogf("PVRKM: device initialise (firmware boot) failed: %s", PVRSRVGetErrorString(eError));
			pxk_mutex_unlock(g_hDeviceInitLock);
			return X_ENODEV;
		}
		PVRXnuLogf("PVRKM: device initialised (firmware running), state %d", (int)g_psDeviceNode->eDevState);
	}
	pxk_mutex_unlock(g_hDeviceInitLock);

	f = OSAllocZMem(sizeof(*f));
	if (f == NULL) {
		return X_ENOMEM;
	}
	f->lock = pxk_mutex_alloc();
	if (f->lock == NULL) {
		OSFreeMem(f);
		return X_ENOMEM;
	}
	sPrivData.psDevNode = g_psDeviceNode;
	sPrivData.psFile = f;
	eError = PVRSRVCommonConnectionConnect(&pvConnectionData, &sPrivData);
	if (eError != PVRSRV_OK) {
		pxk_mutex_free(f->lock);
		OSFreeMem(f);
		return X_ENOMEM;
	}
	f->psConnection = pvConnectionData;
	*file_priv = f;
	return 0;
}

/* Linux PVRSRVDeviceRelease, plus the mappings this file made (Linux: VMAs close on their own). */
void PVRXnuClose(void *file_priv)
{
	struct pvr_xnu_file *f = file_priv;
	PVR_XNU_MMAP_REQ *m;
	if (f == NULL) {
		return;
	}
	surface_producer_close(f->surface_producer);
	while ((m = f->maps) != NULL) {
		f->maps = m->next;
		PVRXnuUnmapPMR(m);
		OSFreeMem(m);
	}
	if (f->psConnection) {
		PVRSRVCommonConnectionDisconnect(f->psConnection);
	}
	pxk_mutex_free(f->lock);
	OSFreeMem(f);
}

int PVRXnuIOSurfaceFD(PVRSRV_DEVICE_NODE *, struct mapple_pvr_iosurface_fd *);
int PVRXnuUserMemoryFD(PVRSRV_DEVICE_NODE *, struct mapple_pvr_user_memory_fd *);
int PVRXnuUserMemorySync(PVRSRV_DEVICE_NODE *, struct mapple_pvr_user_memory_sync *);

/* ------------------------------------------------------------------ ioctls */

static int
copy_string_out(IMG_UINT64 *len_inout, IMG_UINT64 uptr, const char *s)
{
	size_t l = OSStringLength(s);
	if (uptr != 0 && *len_inout != 0) {
		size_t n = l < *len_inout ? l : (size_t)*len_inout;
		if (pxk_copyout(s, (void *)(uintptr_t)uptr, n) != 0) {
			return X_EFAULT;
		}
	}
	*len_inout = l;
	return 0;
}

static int
ioctl_version(struct pvr_xnu_drm_version *v)
{
	int e;
	v->version_major = PVRVERSION_MAJ;
	v->version_minor = PVRVERSION_MIN;
	v->version_patchlevel = PVRVERSION_BUILD;
	if ((e = copy_string_out(&v->name_len, v->name, PVR_DRM_NAME)) != 0 ||
	    (e = copy_string_out(&v->date_len, v->date, PVR_DRM_DRIVER_DATE)) != 0 ||
	    (e = copy_string_out(&v->desc_len, v->desc, PVR_DRM_DRIVER_DESC)) != 0) {
		return e;
	}
	return 0;
}

/* drm_setversion: reports the interface version; a request above it fails as on Linux. */
static int
ioctl_set_version(struct pvr_xnu_drm_set_version *sv)
{
	int err = 0;
	if (sv->drm_di_major != -1 && (sv->drm_di_major != DRM_IF_MAJOR || sv->drm_di_minor < 0 ||
	    sv->drm_di_minor > DRM_IF_MINOR)) {
		err = X_EINVAL;
	}
	if (sv->drm_dd_major != -1 && (sv->drm_dd_major != (int32_t)PVRVERSION_MAJ || sv->drm_dd_minor < 0 ||
	    sv->drm_dd_minor > (int32_t)PVRVERSION_MIN)) {
		err = X_EINVAL;
	}
	sv->drm_di_major = DRM_IF_MAJOR;
	sv->drm_di_minor = DRM_IF_MINOR;
	sv->drm_dd_major = PVRVERSION_MAJ;
	sv->drm_dd_minor = PVRVERSION_MIN;
	return err;
}

/* Linux PVRSRV_BridgeDispatchKM */
static int
ioctl_srvkm_cmd(struct pvr_xnu_file *f, struct pvr_xnu_srvkm_cmd *c)
{
	PVRSRV_BRIDGE_PACKAGE sPkg = { 0 };
	PVRSRV_ERROR eError;
	if (f->psConnection == NULL) {
		return X_EFAULT;
	}
	/* Connect-only (mode 1): RGXInit never ran, so the RGX device bridges (groups >= 128: render, compute, TQ,
	 * kick-sync, ...) would hand out or dereference state that does not exist. Refuse them cleanly; mode 2 (init
	 * without firmware) has that state. */
	if (g_bSkipFWBoot == 1 && (c->bridge_id >= PVRSRV_BRIDGE_RGX_FIRST ||
	    (c->bridge_id == PVRSRV_BRIDGE_MM && c->bridge_func_id == PVRSRV_BRIDGE_MM_DEVMEMINTCTXCREATE))) {
		/* (a device memory context needs RGXInit's MMU/FW registration too) */
		return X_ENOTTY;
	}
	sPkg.ui32BridgeID = c->bridge_id;
	sPkg.ui32FunctionID = c->bridge_func_id;
	sPkg.ui32Size = sizeof(sPkg);
	sPkg.pvParamIn = (void *)(uintptr_t)c->in_data_ptr;
	sPkg.ui32InBufferSize = c->in_data_size;
	sPkg.pvParamOut = (void *)(uintptr_t)c->out_data_ptr;
	sPkg.ui32OutBufferSize = c->out_data_size;
	eError = BridgedDispatchKM(f->psConnection, &sPkg);
	if (g_ui32PVRXnuTrace) {
		/* bridge trace (mp_pvrkm_dbg=2 / host ACOMPAT_KM_TRACE): group/function, sizes, the out struct's head */
		IMG_UINT32 o[4] = { 0 }, i[8] = { 0 };
		(void)pxk_copyin(sPkg.pvParamOut, o, MIN(sizeof(o), (size_t)sPkg.ui32OutBufferSize));
		(void)pxk_copyin(sPkg.pvParamIn, i, MIN(sizeof(i), (size_t)sPkg.ui32InBufferSize));
		PVRXnuLogf("PVRKM: bridge %u/%u in %u out %u -> %d in [%x %x %x %x %x %x %x %x] out [%x %x %x %x]",
		    sPkg.ui32BridgeID, sPkg.ui32FunctionID, sPkg.ui32InBufferSize, sPkg.ui32OutBufferSize, eError,
		    i[0], i[1], i[2], i[3], i[4], i[5], i[6], i[7], o[0], o[1], o[2], o[3]);
	}
	return -OSPVRSRVToNativeError(eError);
}

/* Linux PVRSRV_MMap, on an explicit request (XNU has no mmap for character devices): MAPPLE_PVR_MMAP. */
static int
ioctl_mmap(struct pvr_xnu_file *f, struct mapple_pvr_mmap *a)
{
	PVR_XNU_MMAP_REQ *req;
	PMR *psPMR;
	PVRSRV_ERROR eError;
	PVRSRV_MEMALLOCFLAGS_T uiProt = ((a->prot & 1) ? PVRSRV_MEMALLOCFLAG_CPU_READABLE : 0) |
	    ((a->prot & 2) ? PVRSRV_MEMALLOCFLAG_CPU_WRITEABLE : 0);
	IMG_HANDLE hPMR;

	if (a->fd != -1) {
		return X_ENOTSUP;       /* dma-buf mapping: needs the dma-buf fd type (KM-PORT.md) */
	}
	if (a->length == 0) {
		return X_EINVAL;
	}
	/* New clients name their page unit explicitly. Guessing by alignment cannot
	 * distinguish a 4 KiB tag whose handle is a multiple of four from a native
	 * 16 KiB tag. Keep the old encoding for existing clients. */
	if (a->pad) {
		if ((a->pad != 12 && a->pad != 14) || (a->offset & ((1ull << a->pad) - 1))) return X_EINVAL;
		hPMR = (IMG_HANDLE)(uintptr_t)(a->offset >> a->pad);
	} else {
		hPMR = (IMG_HANDLE)(uintptr_t)((a->offset & (PAGE_SIZE - 1)) ? a->offset >> 12 : a->offset >> PAGE_SHIFT);
	}
	req = OSAllocZMem(sizeof(*req));
	if (req == NULL) {
		return X_ENOMEM;
	}
	/* Validate the logical request against the PMR first. The authenticated
	 * native backing rounds its mapping up without exposing another allocation. */
	req->length = a->length;
	req->prot = a->prot;
	req->fixed = (a->flags & MAPPLE_PVR_MAP_FIXED) != 0;
	req->uaddr = a->addr;
	eError = PVRSRVLookupHandle(f->psConnection->psHandleBase, (void **)&psPMR, hPMR,
	    PVRSRV_HANDLE_TYPE_PHYSMEM_PMR, IMG_TRUE);
	if (eError != PVRSRV_OK) {
		OSFreeMem(req);
		return X_EINVAL;
	}
	eError = PMRMMapPMR(psPMR, req, uiProt);
	PVRSRVReleaseHandle(f->psConnection->psHandleBase, hPMR, PVRSRV_HANDLE_TYPE_PHYSMEM_PMR);
	if (eError != PVRSRV_OK) {
		PVR_DPF((PVR_DBG_ERROR, "%s: PMRMMapPMR failed (%s)", __func__, PVRSRVGetErrorString(eError)));
		OSFreeMem(req);
		return -OSPVRSRVToNativeError(eError);
	}
	pxk_mutex_lock(f->lock);
	req->next = f->maps;
	f->maps = req;
	pxk_mutex_unlock(f->lock);
	a->addr = req->uaddr;
	return 0;
}

static int
ioctl_munmap(struct pvr_xnu_file *f, struct mapple_pvr_munmap *a)
{
	PVR_XNU_MMAP_REQ **pp, *m = NULL;
	pxk_mutex_lock(f->lock);
	for (pp = &f->maps; *pp; pp = &(*pp)->next) {
		if ((*pp)->uaddr == a->addr) {
			m = *pp;
			*pp = m->next;
			break;
		}
	}
	pxk_mutex_unlock(f->lock);
	if (m == NULL) {
		return X_EINVAL;
	}
	PVRXnuUnmapPMR(m);
	OSFreeMem(m);
	return 0;
}

int PVRXnuIoctl(void *file_priv, unsigned long cmd, void *arg)
{
	struct pvr_xnu_file *f = file_priv;
	switch (cmd) {
	case PVR_XNU_DRM_IOCTL_VERSION:
		return ioctl_version(arg);
	case PVR_XNU_DRM_IOCTL_SET_VERSION:
		return ioctl_set_version(arg);
	case PVR_XNU_DRM_IOCTL_SRVKM_CMD:
		return ioctl_srvkm_cmd(f, arg);
	case MAPPLE_PVR_IOSURFACE_FD:
		return PVRXnuIOSurfaceFD(g_psDeviceNode, arg);
	case MAPPLE_PVR_USER_MEMORY_SYNC:
		return PVRXnuUserMemorySync(g_psDeviceNode, arg);
	case MAPPLE_PVR_USER_MEMORY_FD:
		return PVRXnuUserMemoryFD(g_psDeviceNode, arg);
	case MAPPLE_PVR_SHARED_CAPS: {
		struct mapple_pvr_shared_caps *caps = arg;
		caps->version = 1;
		caps->features = MAPPLE_PVR_SHARED_IMPORT | MAPPLE_PVR_SURFACE_SYNC | MAPPLE_PVR_USER_MEMORY_IMPORT |
		    MAPPLE_PVR_SURFACE_WRITTEN_CAP;
		return 0;
	}
	case MAPPLE_PVR_SURFACE_BEGIN: {
		/* Serialize multi-surface installation: two producers listing the same
		 * surfaces in opposite orders must not wait on each other's promises. */
		pxk_mutex_lock(g_hDeviceInitLock);
		pxk_mutex_lock(f->lock);
		int result = surface_producer_begin(&f->surface_producer, arg);
		pxk_mutex_unlock(f->lock);
		pxk_mutex_unlock(g_hDeviceInitLock);
		return result;
	}
	case MAPPLE_PVR_SURFACE_WRITTEN: {
		const struct mapple_pvr_surface_begin *request = arg;
		if (request->flags || request->count > MAPPLE_PVR_SURFACE_MAX) return X_EINVAL;
		int result = 0;
		for (unsigned i = 0; i < request->count; ++i)
			if (pxk_surface_seed_bump(request->ids[i])) result = X_ENOENT;   /* the others still move */
		return result;
	}
	case MAPPLE_PVR_SURFACE_SEAL: {
		pxk_mutex_lock(f->lock);
		int result = surface_producer_seal(f->surface_producer);
		pxk_mutex_unlock(f->lock);
		return result;
	}
	case MAPPLE_PVR_METAL_PUBLISH: {
		pxk_mutex_lock(g_hDeviceInitLock);
		int result = g_psDeviceNode->eDevState == PVRSRV_DEVICE_STATE_ACTIVE ? pxk_metal_publish() : X_ENODEV;
		pxk_mutex_unlock(g_hDeviceInitLock);
		return result;
	}
	case MAPPLE_PVR_MMAP:
		return ioctl_mmap(f, arg);
	case MAPPLE_PVR_MUNMAP:
		return ioctl_munmap(f, arg);
	default:
		return X_ENOTTY;
	}
}

/* ------------------------------------------------------------------ /dev/pvr_sync */

#include "pvr_native_sync.inc"
#include "pvr_surface_sync.inc"

/*
 * mapple: the firmware's GPU utilisation (sysctl kern.mapple_pvr_util, pvr_xnu_kern.c): active, blocked and idle time
 * since the previous call, in the firmware's units, so a read before and after a workload gives its GPU load.
 */
int PVRXnuGpuUtil(IMG_UINT64 *active, IMG_UINT64 *blocked, IMG_UINT64 *idle);
int PVRXnuGpuUtil(IMG_UINT64 *active, IMG_UINT64 *blocked, IMG_UINT64 *idle)
{
	static IMG_HANDLE hUser;
	PVRSRV_RGXDEV_INFO *psDevInfo;
	RGXFWIF_GPU_UTIL_STATS sStats;

	if (g_psDeviceNode == NULL || g_psDeviceNode->pvDevice == NULL) {
		return 6;   /* ENXIO */
	}
	psDevInfo = g_psDeviceNode->pvDevice;
	if (psDevInfo->pfnGetGpuUtilStats == NULL) {
		return 35;  /* EAGAIN */
	}
	if (hUser == NULL && SORgxGpuUtilStatsRegister(&hUser) != PVRSRV_OK) {
		return 12;  /* ENOMEM */
	}
	if (psDevInfo->pfnGetGpuUtilStats(g_psDeviceNode, hUser, &sStats) != PVRSRV_OK || !sStats.bValid) {
		return 35;  /* EAGAIN */
	}
	*active = sStats.ui64GpuStatActive;
	*blocked = sStats.ui64GpuStatBlocked;
	*idle = sStats.ui64GpuStatIdle;
	return 0;
}
