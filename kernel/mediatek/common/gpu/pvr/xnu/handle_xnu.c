/*
 * pvrsrvkm on XNU: the handle back end (handle_impl.h), the counterpart of services/server/env/linux/
 * handle_idr.c. Handles are small integers from 1 up, the lowest free one first (as the Linux IDR), kept in a
 * growable array. Callers (handle.c) serialise access per handle base.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "allocmem.h"
#include "osfunc.h"
#include "handle_impl.h"

#include "pvr_xnu_os.h"

#define ID_VALUE_MIN 1
#define ID_VALUE_MAX 0x7fffffffu

struct _HANDLE_IMPL_BASE_ {
	void **slots;           /* slots[id] = data, NULL = free; slot 0 unused */
	IMG_UINT32 size;        /* allocated slots */
	IMG_UINT32 hint;        /* no free slot below this */
	IMG_UINT32 count;
};

static PVRSRV_ERROR AcquireHandle(HANDLE_IMPL_BASE *b, IMG_HANDLE *phHandle, void *pvData)
{
	IMG_UINT32 id = b->hint < ID_VALUE_MIN ? ID_VALUE_MIN : b->hint;
	while (id < b->size && b->slots[id] != NULL) {
		id++;
	}
	if (id >= b->size) {
		IMG_UINT32 n = b->size ? b->size * 2 : 64;
		void **s;
		if (n > ID_VALUE_MAX) {
			return PVRSRV_ERROR_UNABLE_TO_ADD_HANDLE;
		}
		s = pxk_zalloc((size_t)n * sizeof(void *));
		if (s == NULL) {
			return PVRSRV_ERROR_OUT_OF_MEMORY;
		}
		if (b->slots) {
			for (IMG_UINT32 i = 0; i < b->size; i++) {
				s[i] = b->slots[i];
			}
			pxk_free(b->slots);
		}
		b->slots = s;
		b->size = n;
	}
	b->slots[id] = pvData;
	b->hint = id + 1;
	b->count++;
	*phHandle = (IMG_HANDLE)(uintptr_t)id;
	return PVRSRV_OK;
}

static void **slot(HANDLE_IMPL_BASE *b, IMG_HANDLE h)
{
	uintptr_t id = (uintptr_t)h;
	if (id < ID_VALUE_MIN || id >= b->size || b->slots[id] == NULL) {
		return NULL;
	}
	return &b->slots[id];
}

static PVRSRV_ERROR ReleaseHandle(HANDLE_IMPL_BASE *b, IMG_HANDLE hHandle, void **ppvData)
{
	void **s = slot(b, hHandle);
	if (s == NULL) {
		PVR_DPF((PVR_DBG_ERROR, "%s: invalid handle %p", __func__, hHandle));
		return PVRSRV_ERROR_HANDLE_INDEX_OUT_OF_RANGE;
	}
	if (ppvData) {
		*ppvData = *s;
	}
	*s = NULL;
	b->count--;
	if ((IMG_UINT32)(uintptr_t)hHandle < b->hint) {
		b->hint = (IMG_UINT32)(uintptr_t)hHandle;
	}
	return PVRSRV_OK;
}

static PVRSRV_ERROR GetHandleData(HANDLE_IMPL_BASE *b, IMG_HANDLE hHandle, void **ppvData)
{
	void **s = slot(b, hHandle);
	if (s == NULL) {
		return PVRSRV_ERROR_HANDLE_INDEX_OUT_OF_RANGE;
	}
	*ppvData = *s;
	return PVRSRV_OK;
}

static PVRSRV_ERROR SetHandleData(HANDLE_IMPL_BASE *b, IMG_HANDLE hHandle, void *pvData)
{
	void **s = slot(b, hHandle);
	if (s == NULL) {
		return PVRSRV_ERROR_HANDLE_INDEX_OUT_OF_RANGE;
	}
	*s = pvData;
	return PVRSRV_OK;
}

/* The callback may release the handle it is given (and others). */
static PVRSRV_ERROR IterateOverHandles(HANDLE_IMPL_BASE *b, PFN_HANDLE_ITER pfnHandleIter, void *pvHandleIterData)
{
	for (IMG_UINT32 id = ID_VALUE_MIN; id < b->size; id++) {
		if (b->slots[id] != NULL) {
			PVRSRV_ERROR e = pfnHandleIter((IMG_HANDLE)(uintptr_t)id, pvHandleIterData);
			if (e != PVRSRV_OK) {
				return e;
			}
		}
	}
	return PVRSRV_OK;
}

static PVRSRV_ERROR EnableHandlePurging(HANDLE_IMPL_BASE *b)
{
	PVR_UNREFERENCED_PARAMETER(b);
	return PVRSRV_OK;
}

static PVRSRV_ERROR PurgeHandles(HANDLE_IMPL_BASE *b)
{
	PVR_UNREFERENCED_PARAMETER(b);
	return PVRSRV_OK;
}

static PVRSRV_ERROR CreateHandleBase(HANDLE_IMPL_BASE **ppsBase)
{
	*ppsBase = pxk_zalloc(sizeof(HANDLE_IMPL_BASE));
	return *ppsBase ? PVRSRV_OK : PVRSRV_ERROR_OUT_OF_MEMORY;
}

static PVRSRV_ERROR DestroyHandleBase(HANDLE_IMPL_BASE *b)
{
	if (b->count) {
		PVR_DPF((PVR_DBG_WARNING, "%s: %u handles left", __func__, b->count));
	}
	if (b->slots) {
		pxk_free(b->slots);
	}
	pxk_free(b);
	return PVRSRV_OK;
}

static const HANDLE_IMPL_FUNCTAB g_sHandleFuncTab = {
	.pfnAcquireHandle = AcquireHandle,
	.pfnReleaseHandle = ReleaseHandle,
	.pfnGetHandleData = GetHandleData,
	.pfnSetHandleData = SetHandleData,
	.pfnIterateOverHandles = IterateOverHandles,
	.pfnEnableHandlePurging = EnableHandlePurging,
	.pfnPurgeHandles = PurgeHandles,
	.pfnCreateHandleBase = CreateHandleBase,
	.pfnDestroyHandleBase = DestroyHandleBase,
};

PVRSRV_ERROR PVRSRVHandleGetFuncTable(HANDLE_IMPL_FUNCTAB const **ppsFuncs)
{
	*ppsFuncs = &g_sHandleFuncTab;
	return PVRSRV_OK;
}
