/*
 * pvrsrvkm on XNU: the OS-RAM PMR factory (physmem_osmem.h PhysmemNewOSRamBackedPMR), the counterpart of
 * services/server/env/linux/physmem_osmem_linux.c without its page pools, high-order allocation tuning or
 * unpinning. One PMR = one wired allocation of 16 KiB pages (pxk_pages_alloc: an IOBufferMemoryDescriptor
 * in the kernel), physically scattered, with the effective DDK cache mode set at allocation.
 * Sparse PMRs are not supported yet.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "allocmem.h"
#include "osfunc.h"
#include "pmr.h"
#include "pmr_impl.h"
#include "physheap.h"
#include "physmem_osmem.h"
#include "pvrsrv_memallocflags.h"
#include "devicemem_server_utils.h"

#include "pvr_xnu.h"
#include "pvr_xnu_mmap.h"

typedef struct {
	enum pxk_cache cpu;     /* effective CPU cache mode (DevmemCPUCacheMode, as Linux) */
	void *cookie;           /* pxk_pages_alloc */
	void *kva;              /* mapping retained by the wired descriptor */
	size_t size;
	IMG_UINT32 log2_contiguity;
	PHYS_HEAP *heap;
} XNU_OSMEM;

static PVRSRV_ERROR OSMemLock(PMR_IMPL_PRIVDATA pvPriv)
{
	PVR_UNREFERENCED_PARAMETER(pvPriv);
	return PVRSRV_OK;       /* allocated and wired at creation */
}

static PVRSRV_ERROR OSMemUnlock(PMR_IMPL_PRIVDATA pvPriv, PMR_IMPL_ZOMBIEPAGES *ppvZombiePages)
{
	PVR_UNREFERENCED_PARAMETER(pvPriv);
	*ppvZombiePages = NULL;
	return PVRSRV_OK;
}

static PVRSRV_ERROR OSMemDevPhysAddr(PMR_IMPL_PRIVDATA pvPriv, IMG_UINT32 ui32Log2PageSize, IMG_UINT32 ui32NumOfAddr,
    IMG_DEVMEM_OFFSET_T *puiOffset, IMG_BOOL *pbValid, IMG_DEV_PHYADDR *psDevAddrPtr)
{
	XNU_OSMEM *m = pvPriv;
	if (ui32Log2PageSize > m->log2_contiguity) {
		return PVRSRV_ERROR_PMR_INCOMPATIBLE_CONTIGUITY;
	}
	for (IMG_UINT32 i = 0; i < ui32NumOfAddr; i++) {
		if (!pbValid[i]) continue;
		if (puiOffset[i] >= m->size) return PVRSRV_ERROR_BAD_MAPPING;
		IMG_CPU_PHYADDR cpu = { pxk_pages_phys(m->cookie, (size_t)puiOffset[i]) };
		if (!cpu.uiAddr) return PVRSRV_ERROR_BAD_MAPPING;
		PhysHeapCpuPAddrToDevPAddr(m->heap, 1, &psDevAddrPtr[i], &cpu);
	}
	return PVRSRV_OK;
}

static PVRSRV_ERROR OSMemAcquireKernelMappingData(PMR_IMPL_PRIVDATA pvPriv, size_t uiOffset, size_t uiSize,
    void **ppvKernelAddressOut, IMG_HANDLE *phHandleOut, PMR_FLAGS_T ulFlags)
{
	XNU_OSMEM *m = pvPriv;
	PVR_UNREFERENCED_PARAMETER(ulFlags);
	if (uiOffset > m->size || uiSize > m->size - uiOffset) {
		return PVRSRV_ERROR_BAD_MAPPING;
	}
	*ppvKernelAddressOut = (IMG_BYTE *)m->kva + uiOffset;
	*phHandleOut = NULL;
	return PVRSRV_OK;
}

static void OSMemReleaseKernelMappingData(PMR_IMPL_PRIVDATA pvPriv, IMG_HANDLE hHandle)
{
	PVR_UNREFERENCED_PARAMETER(pvPriv);
	PVR_UNREFERENCED_PARAMETER(hHandle);
}

static PVRSRV_ERROR OSMemReadBytes(PMR_IMPL_PRIVDATA pvPriv, IMG_DEVMEM_OFFSET_T uiOffset, IMG_UINT8 *pcBuffer,
    size_t uiBufSz, size_t *puiNumBytes)
{
	XNU_OSMEM *m = pvPriv;
	*puiNumBytes = 0;
	if (uiOffset >= m->size) {
		return PVRSRV_OK;
	}
	size_t n = MIN(uiBufSz, m->size - (size_t)uiOffset);
	if (m->cpu == PXK_CACHE_WC) {
		OSReadMemoryBarrier();
		OSDeviceMemCopy(pcBuffer, (IMG_BYTE *)m->kva + uiOffset, n);
	} else {
		OSCachedMemCopy(pcBuffer, (IMG_BYTE *)m->kva + uiOffset, n);
	}
	*puiNumBytes = n;
	return PVRSRV_OK;
}

static PVRSRV_ERROR OSMemWriteBytes(PMR_IMPL_PRIVDATA pvPriv, IMG_DEVMEM_OFFSET_T uiOffset, IMG_UINT8 *pcBuffer,
    size_t uiBufSz, size_t *puiNumBytes)
{
	XNU_OSMEM *m = pvPriv;
	*puiNumBytes = 0;
	if (uiOffset >= m->size) {
		return PVRSRV_OK;
	}
	size_t n = MIN(uiBufSz, m->size - (size_t)uiOffset);
	if (m->cpu == PXK_CACHE_WC) {
		OSDeviceMemCopy((IMG_BYTE *)m->kva + uiOffset, pcBuffer, n);
		OSWriteMemoryBarrier();
	} else {
		OSCachedMemCopy((IMG_BYTE *)m->kva + uiOffset, pcBuffer, n);
	}
	*puiNumBytes = n;
	return PVRSRV_OK;
}

static PVRSRV_ERROR OSMemFinalize(PMR_IMPL_PRIVDATA pvPriv)
{
	XNU_OSMEM *m = pvPriv;
	pxk_pages_free(m->cookie);
	OSFreeMem(m);
	return PVRSRV_OK;
}

static PVRSRV_ERROR OSMemFreeZombiePages(PMR_IMPL_ZOMBIEPAGES pvZombiePages)
{
	PVR_UNREFERENCED_PARAMETER(pvZombiePages);
	return PVRSRV_OK;
}

static PVRSRV_ERROR OSMemZombify(PMR_IMPL_PRIVDATA pvPriv, PMR *psPMR)
{
	PVR_UNREFERENCED_PARAMETER(pvPriv);
	PVR_UNREFERENCED_PARAMETER(psPMR);
	return PVRSRV_OK;
}

static PMR_IMPL_FUNCTAB g_sOSMemFuncTab = {
	.pfnLockPhysAddresses = OSMemLock,
	.pfnUnlockPhysAddresses = OSMemUnlock,
	.pfnDevPhysAddr = OSMemDevPhysAddr,
	.pfnAcquireKernelMappingData = OSMemAcquireKernelMappingData,
	.pfnReleaseKernelMappingData = OSMemReleaseKernelMappingData,
	.pfnReadBytes = OSMemReadBytes,
	.pfnWriteBytes = OSMemWriteBytes,
	.pfnFreeZombiePages = OSMemFreeZombiePages,
	.pfnFinalize = OSMemFinalize,
	.pfnZombify = OSMemZombify,
};

void *PVRXnuOSMemBacking(PMR *pmr)
{
	XNU_OSMEM *m = PMRGetPrivateData(pmr, &g_sOSMemFuncTab);
	return m ? m->cookie : NULL;
}

enum osmem_layout {
	OSMEM_BASE_PAGES, OSMEM_VERIFIED_LARGE_PAGES, OSMEM_UNALIGNED,
	OSMEM_FRAGMENTED, OSMEM_ALLOC_FAILED, OSMEM_LAYOUT_COUNT
};

/* MT6855 maps CPU physical addresses directly. An MMU entry for each large
 * GPU page names only its first address. Other GPU pages may be anywhere. */
static enum osmem_layout OSMemCheckLayout(XNU_OSMEM *m, size_t *bad_offset)
{
	if (m->log2_contiguity <= PAGE_SHIFT) return OSMEM_BASE_PAGES;
	size_t mask = ((size_t)1 << m->log2_contiguity) - 1;
	uint64_t base = 0;
	for (size_t off = 0; off < m->size; off += PAGE_SIZE) {
		uint64_t pa = pxk_pages_phys(m->cookie, off);
		size_t within = off & mask;
		if (!within) {
			if (!pa || (pa & mask)) {
				*bad_offset = off;
				return OSMEM_UNALIGNED;
			}
			base = pa;
		} else if (pa != base + within) {
			*bad_offset = off;
			return OSMEM_FRAGMENTED;
		}
	}
	return OSMEM_VERIFIED_LARGE_PAGES;
}

/* Once per origin, size and outcome. No addresses, contents or caller names. */
static void OSMemTraceLayout(CONNECTION_DATA *connection, IMG_UINT32 shift, size_t size,
    enum osmem_layout result, size_t offset)
{
	static unsigned int seen[2][OSMEM_LAYOUT_COUNT];
	static const char *const names[] = {
		"native pages", "verified large pages", "unaligned page", "fragmented page", "allocation failed"
	};
	unsigned int *seen_shifts = &seen[connection != NULL][result];
	unsigned int bit = 1u << shift;
	if (!(__atomic_load_n(seen_shifts, __ATOMIC_RELAXED) & bit) &&
	    !(__atomic_fetch_or(seen_shifts, bit, __ATOMIC_RELAXED) & bit)) {
		PVRXnuLogf("PVRKM: UMA PMR log2=%u bytes=%zu layout=%s offset=%zu origin=%s",
		    shift, size, names[result], offset, connection ? "client" : "driver");
	}
}

PVRSRV_ERROR PhysmemNewOSRamBackedPMR(PHYS_HEAP *psPhysHeap, CONNECTION_DATA *psConnection, IMG_DEVMEM_SIZE_T uiSize,
    IMG_DEVMEM_SIZE_T uiChunkSize, IMG_UINT32 ui32NumPhysChunks, IMG_UINT32 ui32NumVirtChunks,
    IMG_UINT32 *pui32MappingTable, IMG_UINT32 uiLog2PageSize, PVRSRV_MEMALLOCFLAGS_T uiFlags,
    const IMG_CHAR *pszAnnotation, IMG_PID uiPid, PMR **ppsPMROut, IMG_UINT32 ui32PDumpFlags)
{
	XNU_OSMEM *m;
	PVRSRV_ERROR eError;
	IMG_UINT32 ui32Mode;
	PVR_UNREFERENCED_PARAMETER(uiPid);

	if (ui32NumPhysChunks != ui32NumVirtChunks || ui32NumPhysChunks != 1) {
		PVR_DPF((PVR_DBG_ERROR, "%s: sparse PMRs (%u/%u chunks) not supported yet", __func__,
		    ui32NumPhysChunks, ui32NumVirtChunks));
		return PVRSRV_ERROR_NOT_SUPPORTED;
	}
	if (uiLog2PageSize < pxk_client_page_shift()) {
		uiLog2PageSize = pxk_client_page_shift();
	}
	/* PhysMemValidateParams normally supplies this geometry. Preserve it for
	 * direct callers too, before calculating a mask or rounding the length. */
	if (uiLog2PageSize >= 32 || !uiSize || uiSize > SIZE_MAX - (PAGE_SIZE - 1)) {
		return PVRSRV_ERROR_INVALID_PARAMS;
	}
	size_t size = ((size_t)uiSize + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1);
	if (uiSize & (((size_t)1 << uiLog2PageSize) - 1)) return PVRSRV_ERROR_PMR_NOT_PAGE_MULTIPLE;
	eError = DevmemCPUCacheMode(PhysHeapDeviceNode(psPhysHeap), uiFlags, &ui32Mode);
	if (eError != PVRSRV_OK) {
		return eError;
	}
	m = OSAllocZMem(sizeof(*m));
	if (m == NULL) {
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	m->size = size;
	m->log2_contiguity = uiLog2PageSize;
	m->cpu = ui32Mode == PVRSRV_MEMALLOCFLAG_CPU_CACHED ? PXK_CACHE_CACHED : PXK_CACHE_WC;
	m->heap = psPhysHeap;
	m->cookie = pxk_pages_alloc(m->size, m->cpu, &m->kva);
	if (m->cookie == NULL) {
		OSMemTraceLayout(psConnection, uiLog2PageSize, size, OSMEM_ALLOC_FAILED, 0);
		OSFreeMem(m);
		return PVRSRV_ERROR_PMR_FAILED_TO_ALLOC_PAGES;
	}
	size_t bad_offset = 0;
	enum osmem_layout layout = OSMemCheckLayout(m, &bad_offset);
	OSMemTraceLayout(psConnection, uiLog2PageSize, size, layout, bad_offset);
	if (layout == OSMEM_UNALIGNED || layout == OSMEM_FRAGMENTED) {
		OSMemFinalize(m);
		return PVRSRV_ERROR_PMR_INCOMPATIBLE_CONTIGUITY;
	}
	if (PVRSRV_CHECK_POISON_ON_ALLOC(uiFlags)) {
		OSDeviceMemSet(m->kva, PVRSRV_POISON_ON_ALLOC_VALUE, m->size);
	}
	if (m->cpu == PXK_CACHE_WC) {
		OSWriteMemoryBarrier();
	} else {
		pxk_dcache_flush(m->kva, m->size);
	}

	eError = PMRCreatePMR(psPhysHeap, uiSize, uiChunkSize, ui32NumPhysChunks, ui32NumVirtChunks, pui32MappingTable,
	    uiLog2PageSize, (PMR_FLAGS_T)(uiFlags & PVRSRV_MEMALLOCFLAGS_PMRFLAGSMASK), pszAnnotation, &g_sOSMemFuncTab, m, PMR_TYPE_OSMEM, ppsPMROut,
	    ui32PDumpFlags);
	if (eError != PVRSRV_OK) {
		OSMemFinalize(m);
		return eError;
	}
	return PVRSRV_OK;
}
