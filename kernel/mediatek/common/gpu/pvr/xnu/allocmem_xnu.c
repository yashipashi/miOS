/*
 * pvrsrvkm on XNU: kernel heap (services/shared/include/allocmem.h), as services/server/env/linux/allocmem.c
 * without the process-stats accounting (PVRSRV_ENABLE_PROCESS_STATS is off in this build).
 */
#include "img_defs.h"
#include "img_types.h"
#include "allocmem.h"

#include "pvr_xnu_os.h"

/* allocmem.h wraps OSFreeMem/OSFreeMemNoStats in macros that poison the pointer; define the functions. */
#undef OSFreeMem
#undef OSFreeMemNoStats
#undef OSAllocMem
#undef OSAllocZMem

void *OSAllocMem(IMG_UINT32 ui32Size)
{
	return ui32Size ? pxk_malloc(ui32Size) : NULL;
}
void *OSAllocZMem(IMG_UINT32 ui32Size)
{
	return ui32Size ? pxk_zalloc(ui32Size) : NULL;
}
void *OSAllocMemNoStats(IMG_UINT32 ui32Size)
{
	return OSAllocMem(ui32Size);
}
void *OSAllocZMemNoStats(IMG_UINT32 ui32Size)
{
	return OSAllocZMem(ui32Size);
}
void OSFreeMem(void *pvCpuVAddr)
{
	if (pvCpuVAddr) {
		pxk_free(pvCpuVAddr);
	}
}
void OSFreeMemNoStats(void *pvCpuVAddr)
{
	OSFreeMem(pvCpuVAddr);
}
