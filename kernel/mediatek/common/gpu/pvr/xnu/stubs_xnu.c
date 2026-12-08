/*
 * pvrsrvkm on XNU: OS services not ported yet. Each returns PVRSRV_ERROR_NOT_SUPPORTED (or the Linux
 * equivalent of "absent") so the bridge calls that need them fail cleanly. See mapple/gpu/powervr/KM-PORT.md,
 * "Remaining work", for what replaces each:
 *   - dma-buf import/export (physmem_dmabuf.h): an XNU fd type wrapping a PMR / an IOSurface;
 *   - native fences (pvr_sync.h): sync_file-like fds and SW timelines on /dev/pvr_sync.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "osfunc.h"
#include "device.h"
#include "connection_server.h"
#include "pmr.h"
#include "physmem_dmabuf.h"
#include "physmem_osmem.h"

#include "pvr_sync.h"

#include "pvr_dmabuf_xnu.inc"

PVRSRV_ERROR sync_dump_fence(void *sw_fence_obj, DUMPDEBUG_PRINTF_FUNC *dump_debug_printf, void *dump_debug_file)
{
	return PVRSRV_ERROR_NOT_SUPPORTED;
}
PVRSRV_ERROR sync_sw_dump_timeline(void *sw_timeline_obj, DUMPDEBUG_PRINTF_FUNC *dump_debug_printf,
    void *dump_debug_file)
{
	return PVRSRV_ERROR_NOT_SUPPORTED;
}
