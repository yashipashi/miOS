/*
 * pvrsrvkm on XNU: event objects (osfunc.h OSEventObject*), with the semantics of
 * services/server/env/linux/event.c: an event object counts its signals; each opened OS handle remembers the
 * count it last saw, and a wait returns at once if the object was signalled since, else sleeps until a signal
 * or the timeout.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "osfunc.h"
#include "pvrsrv.h"

#include "pvr_xnu_os.h"

#define EVENT_OBJECT_TIMEOUT_US (100000ULL)     /* release value of the Linux env */

typedef struct {
	void *lock;
	void *cond;
	IMG_UINT32 count;
	IMG_UINT32 opens;
} XNU_EVENT_LIST;

typedef struct {
	XNU_EVENT_LIST *list;
	IMG_UINT32 seen;
} XNU_EVENT;

PVRSRV_ERROR OSEventObjectCreate(const IMG_CHAR *pszName, IMG_HANDLE *hEventObject)
{
	XNU_EVENT_LIST *l = pxk_zalloc(sizeof(*l));
	PVR_UNREFERENCED_PARAMETER(pszName);
	if (l == NULL) {
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	l->lock = pxk_mutex_alloc();
	l->cond = pxk_cond_alloc();
	if (l->lock == NULL || l->cond == NULL) {
		if (l->lock) {
			pxk_mutex_free(l->lock);
		}
		if (l->cond) {
			pxk_cond_free(l->cond);
		}
		pxk_free(l);
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	*hEventObject = l;
	return PVRSRV_OK;
}

PVRSRV_ERROR OSEventObjectDestroy(IMG_HANDLE hEventObject)
{
	XNU_EVENT_LIST *l = hEventObject;
	if (l == NULL) {
		return PVRSRV_ERROR_INVALID_PARAMS;
	}
	if (l->opens != 0) {
		PVR_DPF((PVR_DBG_ERROR, "%s: %u handles still open", __func__, l->opens));
		return PVRSRV_ERROR_UNABLE_TO_DESTROY_EVENT;
	}
	pxk_mutex_free(l->lock);
	pxk_cond_free(l->cond);
	pxk_free(l);
	return PVRSRV_OK;
}

PVRSRV_ERROR OSEventObjectOpen(IMG_HANDLE hEventObject, IMG_HANDLE *phOSEvent)
{
	XNU_EVENT_LIST *l = hEventObject;
	XNU_EVENT *e = pxk_zalloc(sizeof(*e));
	if (e == NULL) {
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	e->list = l;
	pxk_mutex_lock(l->lock);
	e->seen = l->count;
	l->opens++;
	pxk_mutex_unlock(l->lock);
	*phOSEvent = e;
	return PVRSRV_OK;
}

PVRSRV_ERROR OSEventObjectClose(IMG_HANDLE hOSEventKM)
{
	XNU_EVENT *e = hOSEventKM;
	if (e == NULL) {
		return PVRSRV_ERROR_INVALID_PARAMS;
	}
	pxk_mutex_lock(e->list->lock);
	e->list->opens--;
	pxk_mutex_unlock(e->list->lock);
	pxk_free(e);
	return PVRSRV_OK;
}

PVRSRV_ERROR OSEventObjectSignal(IMG_HANDLE hEventObject)
{
	XNU_EVENT_LIST *l = hEventObject;
	pxk_mutex_lock(l->lock);
	l->count++;
	pxk_cond_broadcast(l->cond);
	pxk_mutex_unlock(l->lock);
	return PVRSRV_OK;
}

PVRSRV_ERROR OSEventObjectWaitTimeout(IMG_HANDLE hOSEventKM, IMG_UINT64 uiTimeoutus)
{
	XNU_EVENT *e = hOSEventKM;
	XNU_EVENT_LIST *l = e->list;
	PVRSRV_DATA *psPVRSRVData = PVRSRVGetPVRSRVData();
	IMG_UINT64 deadline = OSClockus64() + uiTimeoutus;
	PVRSRV_ERROR err = PVRSRV_OK;

	if (psPVRSRVData && psPVRSRVData->eServicesState != PVRSRV_SERVICES_STATE_OK) {
		return PVRSRV_ERROR_TIMEOUT;
	}
	pxk_mutex_lock(l->lock);
	while (e->seen == l->count) {
		IMG_UINT64 now = OSClockus64();
		if (now >= deadline || pxk_cond_wait(l->cond, l->lock, deadline - now)) {
			if (e->seen == l->count) {
				err = PVRSRV_ERROR_TIMEOUT;
			}
			break;
		}
	}
	e->seen = l->count;
	pxk_mutex_unlock(l->lock);
	return err;
}

PVRSRV_ERROR OSEventObjectWait(IMG_HANDLE hOSEventKM)
{
	return OSEventObjectWaitTimeout(hOSEventKM, EVENT_OBJECT_TIMEOUT_US);
}

void OSEventObjectDumpDebugInfo(IMG_HANDLE hOSEventKM)
{
	XNU_EVENT *e = hOSEventKM;
	PVR_LOG(("event %p: seen %u, count %u, opens %u", e, e->seen, e->list->count, e->list->opens));
}
