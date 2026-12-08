/*
 * pvrsrvkm on XNU: CPU mappings of PMRs into user space (pmr_os.h OSMMapPMRGeneric), the counterpart of
 * services/server/env/linux/pmr_os.c. Reached from the MAPPLE_PVR_MMAP ioctl (pvr_xnu_module.c), which stands
 * in for mmap(2) on the render node (MAPPLE_PVR_MMAP). The PMR is referenced and its physical addresses locked for as long as
 * the mapping exists; PVRXnuUnmapPMR undoes both.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "allocmem.h"
#include "osfunc.h"
#include "pmr.h"
#include "pmr_os.h"
#include "physheap.h"
#include "devicemem_server_utils.h"

#include "pvr_xnu.h"
#include "pvr_xnu_mmap.h"

extern int PVRXnuReadOnlyPMR(PMR *pmr);

PVRSRV_ERROR OSMMapPMRGeneric(PMR *psPMR, PMR_MMAP_DATA pOSMMapData)
{
	PVR_XNU_MMAP_REQ *req = pOSMMapData;
	PVRSRV_DEVICE_NODE *psDevNode = PMR_DeviceNode(psPMR);
	IMG_DEVMEM_SIZE_T uiPmrSize;
	IMG_UINT32 uiLog2PageSize, uiNumPages, i;
	IMG_CPU_PHYADDR *pasCpuPAddr = NULL;
	IMG_BOOL *pbValid = NULL;
	IMG_UINT64 *pa = NULL;
	IMG_UINT32 ui32CPUCacheFlags;
	enum pxk_cache cache;
	PVRSRV_ERROR eError;

    if ((req->prot & 2) && PVRXnuReadOnlyPMR(psPMR)) return PVRSRV_ERROR_PMR_NOT_PERMITTED;
	PMR_LogicalSize(psPMR, &uiPmrSize);
	if (req->length == 0 || req->length > uiPmrSize) {
		return PVRSRV_ERROR_BAD_MAPPING;
	}
	uiLog2PageSize = PMR_GetLog2Contiguity(psPMR);
	void *backing = PVRXnuOSMemBacking(psPMR);
	if (uiLog2PageSize < PAGE_SHIFT && !backing) {
		/* Sub-native-page PMRs need the authenticated, zero-padded native
		 * allocation. Arbitrary physical ranges cannot expose adjacent bytes. */
		PVR_DPF((PVR_DBG_ERROR, "%s: PMR contiguity 2^%u below the CPU page size", __func__, uiLog2PageSize));
		return PVRSRV_ERROR_BAD_MAPPING;
	}
	uiNumPages = (IMG_UINT32)((req->length + (1ULL << uiLog2PageSize) - 1) >> uiLog2PageSize);

	eError = DevmemCPUCacheMode(psDevNode, PMR_Flags(psPMR), &ui32CPUCacheFlags);
	if (eError != PVRSRV_OK) {
		return eError;
	}
	switch (ui32CPUCacheFlags) {
	case PVRSRV_MEMALLOCFLAG_CPU_UNCACHED:
	case PVRSRV_MEMALLOCFLAG_CPU_UNCACHED_WC:
		cache = PXK_CACHE_WC;
		break;
	case PVRSRV_MEMALLOCFLAG_CPU_CACHED:
		/* As the Linux env: LMA (carve-out) memory is mapped write-combined for the CPU. */
		cache = PhysHeapGetType(PMR_PhysHeap(psPMR)) == PHYS_HEAP_TYPE_LMA ? PXK_CACHE_WC : PXK_CACHE_CACHED;
		break;
	default:
		return PVRSRV_ERROR_INVALID_PARAMS;
	}

	PMRRefPMR(psPMR);
	eError = PMRLockSysPhysAddresses(psPMR);
	if (eError != PVRSRV_OK) {
		goto unref;
	}
	PMRLockPMR(psPMR);
	PMRCpuMapCountIncr(psPMR);
	PMRUnlockPMR(psPMR);

	pasCpuPAddr = OSAllocMem(uiNumPages * sizeof(*pasCpuPAddr));
	pbValid = OSAllocMem(uiNumPages * sizeof(*pbValid));
	pa = OSAllocMem(uiNumPages * sizeof(*pa));
	if (pasCpuPAddr == NULL || pbValid == NULL || pa == NULL) {
		eError = PVRSRV_ERROR_OUT_OF_MEMORY;
		goto unlock;
	}
	eError = PMR_CpuPhysAddr(psPMR, uiLog2PageSize, uiNumPages, 0, pasCpuPAddr, pbValid);
	if (eError != PVRSRV_OK) {
		goto unlock;
	}
	for (i = 0; i < uiNumPages; i++) {
		if (!pbValid[i]) {
			/* Sparse holes: Linux maps a zero page lazily. Not supported yet. */
			eError = PVRSRV_ERROR_PMR_CPU_PAGE_MAP_FAILED;
			goto unlock;
		}
		pa[i] = pasCpuPAddr[i].uiAddr;
	}
	if (!backing) {
		int cached;
		backing = PVRXnuSurfaceBacking(psPMR, &cached);
		if (backing) cache = cached ? PXK_CACHE_CACHED : PXK_CACHE_WC;
	}
	if (pxk_user_map(backing, req->length, pa, uiNumPages, uiLog2PageSize, cache, (req->prot & 2) != 0, req->fixed,
	    &req->uaddr, &req->cookie) != 0) {
		eError = PVRSRV_ERROR_PMR_CPU_PAGE_MAP_FAILED;
		goto unlock;
	}
	req->pmr = psPMR;
	OSFreeMem(pa);
	OSFreeMem(pbValid);
	OSFreeMem(pasCpuPAddr);
	return PVRSRV_OK;

unlock:
	if (pa) {
		OSFreeMem(pa);
	}
	if (pbValid) {
		OSFreeMem(pbValid);
	}
	if (pasCpuPAddr) {
		OSFreeMem(pasCpuPAddr);
	}
	PMRLockPMR(psPMR);
	PMRCpuMapCountDecr(psPMR);
	PMRUnlockPMR(psPMR);
	PMRUnlockSysPhysAddresses(psPMR);
unref:
	PMRUnrefPMR(psPMR);
	return eError;
}

void PVRXnuUnmapPMR(PVR_XNU_MMAP_REQ *req)
{
	pxk_user_unmap(req->cookie);
	PMRLockPMR(req->pmr);
	PMRCpuMapCountDecr(req->pmr);
	PMRUnlockPMR(req->pmr);
	PMRUnlockSysPhysAddresses(req->pmr);
	PMRUnrefPMR(req->pmr);
}
