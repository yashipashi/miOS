/* SPDX-License-Identifier: GPL-2.0-or-later OR MIT
 * Retained PMR/IOSurface descriptor imports. The native fd payload keeps its
 * backing alive independently of a services connection or an importing task.
 */
#include "allocmem.h"
#include "pmr_impl.h"
#include "physheap.h"
#include "pvrsrv_memallocflags.h"
#include "pvr_xnu.h"
#include "pvr_xnu_uapi.h"

typedef struct {
	IMG_UINT32 refs;
	void *lock;
	PVRSRV_DEVICE_NODE *device;
	PMR *pmr;
	void *surface;
	void *kva;
	IMG_DEVMEM_SIZE_T size;
	int cached;
} XNU_DMABUF;

typedef struct {
	void *surface, *kva;
	IMG_DEVMEM_SIZE_T size;
	PHYS_HEAP *heap;
	int cached;
} XNU_SURFACE_PMR;

static PVRSRV_ERROR SurfaceLock(PMR_IMPL_PRIVDATA p)
{
	pxk_surface_before_read(((XNU_SURFACE_PMR *)p)->surface);
	return PVRSRV_OK;
}
static PVRSRV_ERROR SurfaceUnlock(PMR_IMPL_PRIVDATA p, PMR_IMPL_ZOMBIEPAGES *z)
{
	*z = NULL;
	pxk_surface_wrote(((XNU_SURFACE_PMR *)p)->surface);
	return PVRSRV_OK;
}
static PVRSRV_ERROR SurfacePhys(PMR_IMPL_PRIVDATA p, IMG_UINT32 shift, IMG_UINT32 n,
    IMG_DEVMEM_OFFSET_T *offsets, IMG_BOOL *valid, IMG_DEV_PHYADDR *addresses)
{
	XNU_SURFACE_PMR *m = p;
	if (shift > PAGE_SHIFT) return PVRSRV_ERROR_PMR_INCOMPATIBLE_CONTIGUITY;
	for (IMG_UINT32 i = 0; i < n; ++i) {
		if (!valid[i]) continue;
		if (offsets[i] >= m->size) return PVRSRV_ERROR_BAD_MAPPING;
		IMG_CPU_PHYADDR cpu = { pxk_surface_phys(m->surface, offsets[i]) };
		if (!cpu.uiAddr) return PVRSRV_ERROR_BAD_MAPPING;
		PhysHeapCpuPAddrToDevPAddr(m->heap, 1, &addresses[i], &cpu);
	}
	return PVRSRV_OK;
}
static PVRSRV_ERROR SurfaceMap(PMR_IMPL_PRIVDATA p, size_t offset, size_t size,
    void **address, IMG_HANDLE *handle, PMR_FLAGS_T flags)
{
	XNU_SURFACE_PMR *m = p;
	(void)flags;
	if (offset > m->size || size > m->size - offset) return PVRSRV_ERROR_BAD_MAPPING;
	*address = (IMG_BYTE *)m->kva + offset;
	*handle = NULL;
	return PVRSRV_OK;
}
static void SurfaceUnmap(PMR_IMPL_PRIVDATA p, IMG_HANDLE handle) { (void)p; (void)handle; }
static PVRSRV_ERROR SurfaceRead(PMR_IMPL_PRIVDATA p, IMG_DEVMEM_OFFSET_T offset,
    IMG_UINT8 *out, size_t size, size_t *done)
{
	XNU_SURFACE_PMR *m = p;
	*done = offset < m->size ? MIN(size, m->size - offset) : 0;
	if (*done) {
		if (m->cached) pxk_dcache_flush((IMG_BYTE *)m->kva + offset, *done);
		OSDeviceMemCopy(out, (IMG_BYTE *)m->kva + offset, *done);
	}
	return PVRSRV_OK;
}
static PVRSRV_ERROR SurfaceWrite(PMR_IMPL_PRIVDATA p, IMG_DEVMEM_OFFSET_T offset,
    IMG_UINT8 *in, size_t size, size_t *done)
{
	XNU_SURFACE_PMR *m = p;
    if (pxk_surface_read_only(m->surface)) { *done = 0; return PVRSRV_ERROR_PMR_NOT_PERMITTED; }
	*done = offset < m->size ? MIN(size, m->size - offset) : 0;
	if (*done) {
		OSDeviceMemCopy((IMG_BYTE *)m->kva + offset, in, *done);
		if (m->cached) pxk_dcache_flush((IMG_BYTE *)m->kva + offset, *done);
		OSWriteMemoryBarrier();
	}
	return PVRSRV_OK;
}
static PVRSRV_ERROR SurfaceFree(PMR_IMPL_PRIVDATA p)
{
	XNU_SURFACE_PMR *m = p;
	pxk_surface_release(m->surface);
	OSFreeMem(m);
	return PVRSRV_OK;
}
static PMR_IMPL_FUNCTAB surface_functions = {
	.pfnLockPhysAddresses = SurfaceLock, .pfnUnlockPhysAddresses = SurfaceUnlock,
	.pfnDevPhysAddr = SurfacePhys, .pfnAcquireKernelMappingData = SurfaceMap,
	.pfnReleaseKernelMappingData = SurfaceUnmap, .pfnReadBytes = SurfaceRead,
	.pfnWriteBytes = SurfaceWrite, .pfnFinalize = SurfaceFree,
};

/* A native read-only import cannot acquire GPU writes through a later mapping. */
int PVRXnuReadOnlyPMR(PMR *pmr)
{
    XNU_SURFACE_PMR *m = PMRGetPrivateData(pmr, &surface_functions);
    return m && pxk_surface_read_only(m->surface);
}

void *PVRXnuSurfaceBacking(PMR *pmr, int *cached)
{
	XNU_SURFACE_PMR *m = PMRGetPrivateData(pmr, &surface_functions);
	if (!m) return NULL;
	*cached = m->cached;
	return pxk_surface_descriptor(m->surface);
}

static void DmaRef(void *p) { __atomic_add_fetch(&((XNU_DMABUF *)p)->refs, 1, __ATOMIC_RELAXED); }
static void DmaUnref(void *p)
{
	XNU_DMABUF *b = p;
	if (__atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL)) return;
	if (b->pmr) PMRUnrefPMR(b->pmr);
	if (b->surface) pxk_surface_release(b->surface);
	pxk_mutex_free(b->lock);
	OSFreeMem(b);
}
static XNU_DMABUF *DmaNew(PVRSRV_DEVICE_NODE *device)
{
	XNU_DMABUF *b = OSAllocZMem(sizeof(*b));
	if (!b) return NULL;
	b->refs = 1;
	b->device = device;
	b->lock = pxk_mutex_alloc();
	if (!b->lock) { OSFreeMem(b); return NULL; }
	return b;
}

int PVRXnuIOSurfaceFD(PVRSRV_DEVICE_NODE *device, struct mapple_pvr_iosurface_fd *a)
{
	if (a->plane || a->flags || !device) return 22;
	a->fd = -1;
	XNU_DMABUF *b = DmaNew(device);
	if (!b) return 12;
	b->surface = pxk_surface_acquire(a->surface_id, &b->size, &b->kva, &b->cached);
	if (!b->surface) { DmaUnref(b); return 22; }
	int error = pxk_dmabuf_fd_create(b, DmaRef, DmaUnref, &a->fd);
	DmaUnref(b);
	return error;
}

int PVRXnuUserMemorySync(PVRSRV_DEVICE_NODE *device, struct mapple_pvr_user_memory_sync *a)
{
    XNU_DMABUF *b;
    if (a->after > 1) return 22;
    if (pxk_dmabuf_fd_acquire(a->fd, (void **)&b)) return 9;
    int error = 0;
    if (device != b->device || !b->surface) error = 22;
    else if (a->after) pxk_surface_wrote(b->surface);
    else pxk_surface_before_read(b->surface);
    OSWriteMemoryBarrier();
    DmaUnref(b);
    return error;
}

int PVRXnuUserMemoryFD(PVRSRV_DEVICE_NODE *device, struct mapple_pvr_user_memory_fd *a)
{
    a->fd = -1;
    if (!device || (a->flags & ~MAPPLE_PVR_USER_READ_ONLY)) return 22;
    XNU_DMABUF *b = DmaNew(device);
    if (!b) return 12;
    b->surface = pxk_user_memory_acquire(a->address, a->length,
        (a->flags & MAPPLE_PVR_USER_READ_ONLY) != 0, &b->kva);
    if (!b->surface) { DmaUnref(b); return 22; }
    b->size = a->length; b->cached = 1;
    int error = pxk_dmabuf_fd_create(b, DmaRef, DmaUnref, &a->fd);
    DmaUnref(b);
    return error;
}

PVRSRV_ERROR PhysmemExportDmaBuf(CONNECTION_DATA *connection, PVRSRV_DEVICE_NODE *device,
    PMR *pmr, IMG_INT *fd)
{
	(void)connection;
	XNU_DMABUF *b = DmaNew(device);
	if (!b) return PVRSRV_ERROR_OUT_OF_MEMORY;
	PMRRefPMR(pmr);
	b->pmr = pmr;
	PMR_LogicalSize(pmr, &b->size);
	int error = pxk_dmabuf_fd_create(b, DmaRef, DmaUnref, fd);
	DmaUnref(b);
	return error ? PVRSRV_ERROR_OUT_OF_MEMORY : PVRSRV_OK;
}

PVRSRV_ERROR PhysmemImportDmaBuf(CONNECTION_DATA *connection, PVRSRV_DEVICE_NODE *device,
    IMG_INT fd, PVRSRV_MEMALLOCFLAGS_T flags, IMG_UINT32 name_size,
    const IMG_CHAR name[DEVMEM_ANNOTATION_MAX_LEN], PMR **pmr,
    IMG_DEVMEM_SIZE_T *size, IMG_DEVMEM_ALIGN_T *alignment)
{
	(void)connection; (void)name_size; (void)name;
	XNU_DMABUF *b;
	if (pxk_dmabuf_fd_acquire(fd, (void **)&b)) return PVRSRV_ERROR_BAD_MAPPING;
	PVRSRV_ERROR e = PVRSRV_ERROR_INVALID_PARAMS;
	pxk_mutex_lock(b->lock);
	if (device != b->device || PVRSRV_CHECK_POISON_ON_ALLOC(flags) || PVRSRV_CHECK_POISON_ON_FREE(flags)) goto done;
    /* The fd carries the caller's access promise, not permissions a subsequent importer
     * may upgrade. The native MMU mapping hook also strips writes from every alias. */
    if (b->surface && pxk_surface_read_only(b->surface)) {
        if (PVRSRV_CHECK_ZERO_ON_ALLOC(flags)) { e = PVRSRV_ERROR_PMR_NOT_PERMITTED; goto done; }
        flags &= ~(PVRSRV_MEMALLOCFLAG_GPU_WRITEABLE | PVRSRV_MEMALLOCFLAG_CPU_WRITEABLE);
    }
	if (!b->pmr) {
		XNU_SURFACE_PMR *m = OSAllocZMem(sizeof(*m));
		if (!m) { e = PVRSRV_ERROR_OUT_OF_MEMORY; goto done; }
		m->surface = b->surface; m->kva = b->kva; m->size = b->size; m->cached = b->cached;
		m->heap = device->apsPhysHeap[PVRSRV_PHYS_HEAP_EXTERNAL];
		if (!m->heap) { OSFreeMem(m); e = PVRSRV_ERROR_NOT_SUPPORTED; goto done; }
		/* Native pages must really provide the CPU-page contiguity we promise. */
		for (size_t offset = 0; offset < m->size; offset += PAGE_SIZE) {
			uint64_t pa = pxk_surface_phys(m->surface, offset);
			if (!pa || (pa & (PAGE_SIZE - 1)) ||
			    pxk_surface_phys(m->surface, offset + PAGE_SIZE - 1) != pa + PAGE_SIZE - 1) {
				OSFreeMem(m); e = PVRSRV_ERROR_PMR_INCOMPATIBLE_CONTIGUITY; goto done;
			}
		}
		/* Like Linux's dma-buf PMR creation, initialize only the first
		 * imported PMR. A second import shares its existing contents. */
		if (PVRSRV_CHECK_ZERO_ON_ALLOC(flags)) {
			enum pxk_zero_result initialized = pxk_surface_zero(m->surface);
			if (initialized != PXK_ZERO_OK) {
				e = initialized == PXK_ZERO_TIMEOUT ? PVRSRV_ERROR_TIMEOUT :
				    initialized == PXK_ZERO_READ_ONLY ? PVRSRV_ERROR_PMR_NOT_PERMITTED :
				    initialized == PXK_ZERO_UNSUPPORTED ? PVRSRV_ERROR_NOT_SUPPORTED : PVRSRV_ERROR_BAD_MAPPING;
				OSFreeMem(m); goto done;
			}
		}
		pxk_surface_retain(m->surface);
		IMG_UINT32 mapping = 0;
		flags &= ~PVRSRV_MEMALLOCFLAG_CPU_CACHE_MODE_MASK;
		/* CPU_CACHED is DevmemCPUCacheMode's internal result, not an
		 * accepted PMR request. Preserve cached non-snooping backing with
		 * the public incoherent mode so a later CPU map can normalize it. */
		flags |= m->cached ? PVRSRV_MEMALLOCFLAG_CPU_CACHE_INCOHERENT : PVRSRV_MEMALLOCFLAG_CPU_UNCACHED_WC;
		e = PMRCreatePMR(m->heap, m->size, m->size, 1, 1, &mapping, PAGE_SHIFT,
		    flags & PVRSRV_MEMALLOCFLAGS_PMRFLAGSMASK, "IOSurface", &surface_functions, m,
		    PMR_TYPE_DMABUF, &b->pmr, 0);
		if (e != PVRSRV_OK) { SurfaceFree(m); goto done; }
	}
	/* An exported PMR cannot gain permissions on reimport. */
	PVRSRV_MEMALLOCFLAGS_T access = PVRSRV_MEMALLOCFLAG_CPU_READABLE | PVRSRV_MEMALLOCFLAG_CPU_WRITEABLE |
	    PVRSRV_MEMALLOCFLAG_GPU_READABLE | PVRSRV_MEMALLOCFLAG_GPU_WRITEABLE;
	if ((flags & access) & ~PMR_Flags(b->pmr)) { e = PVRSRV_ERROR_INVALID_PARAMS; goto done; }
	PMRRefPMR(b->pmr);
	e = PVRSRV_OK;
	*pmr = b->pmr; *size = b->size; *alignment = PAGE_SIZE;
done:
	pxk_mutex_unlock(b->lock);
	DmaUnref(b);
	return e;
}

PVRSRV_ERROR PhysmemImportDmaBufLocked(CONNECTION_DATA *c, PVRSRV_DEVICE_NODE *d, IMG_INT fd,
    PVRSRV_MEMALLOCFLAGS_T flags, IMG_UINT32 n, const IMG_CHAR name[DEVMEM_ANNOTATION_MAX_LEN],
    PMR **pmr, IMG_DEVMEM_SIZE_T *size, IMG_DEVMEM_ALIGN_T *alignment)
{
	PVRSRV_ERROR e = PhysmemImportDmaBuf(c, d, fd, flags, n, name, pmr, size, alignment);
	if (e == PVRSRV_OK) {
		e = PMRLockSysPhysAddresses(*pmr);
		if (e != PVRSRV_OK) PMRUnrefPMR(*pmr);
	}
	return e;
}

PVRSRV_ERROR PhysmemImportSparseDmaBuf(CONNECTION_DATA *c, PVRSRV_DEVICE_NODE *d, IMG_INT fd,
    PVRSRV_MEMALLOCFLAGS_T flags, IMG_DEVMEM_SIZE_T chunk, IMG_UINT32 phys, IMG_UINT32 virt,
    IMG_UINT32 *mapping, IMG_UINT32 n, const IMG_CHAR name[DEVMEM_ANNOTATION_MAX_LEN],
    PMR **pmr, IMG_DEVMEM_SIZE_T *size, IMG_DEVMEM_ALIGN_T *alignment)
{
	if (phys != 1 || virt != 1 || !mapping || mapping[0]) return PVRSRV_ERROR_NOT_SUPPORTED;
	PVRSRV_ERROR e = PhysmemImportDmaBuf(c, d, fd, flags, n, name, pmr, size, alignment);
	if (e == PVRSRV_OK && chunk != *size) { PMRUnrefPMR(*pmr); return PVRSRV_ERROR_NOT_SUPPORTED; }
	return e;
}
