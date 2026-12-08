/*
 * mapple: XNU version of services/server/env/linux/pvr_sync.h (the native-fence interface the services server
 * calls). Same functions; the Linux `struct device` becomes an opaque pointer. Implemented in pvr_xnu_sync.c.
 */
#ifndef _PVR_SYNC_H
#define _PVR_SYNC_H

#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_fd_sync_kernel.h"
#include "pvr_debug.h"

PVRSRV_ERROR pvr_sync_register_functions(void);
int pvr_sync_init(void);
void pvr_sync_deinit(void);
PVRSRV_ERROR pvr_sync_device_init(void *dev);
void pvr_sync_device_deinit(void *dev);
PVRSRV_ERROR pvr_sync_fence_wait(void *fence, IMG_UINT32 timeout_in_ms);
PVRSRV_ERROR pvr_sync_fence_release(void *fence);
PVRSRV_ERROR pvr_sync_fence_get(int fence_fd, void **fence_out);
PVRSRV_ERROR pvr_sync_sw_timeline_fence_create(int timeline_fd, const char *fence_name, int *fence_fd_out,
    IMG_UINT64 *sync_pt_idx);
PVRSRV_ERROR pvr_sync_sw_timeline_advance(void *timeline, IMG_UINT64 *sync_pt_idx);
PVRSRV_ERROR pvr_sync_sw_timeline_release(void *timeline);
PVRSRV_ERROR pvr_sync_sw_timeline_get(int timeline_fd, void **timeline_out);
PVRSRV_ERROR sync_dump_fence(void *sw_fence_obj, DUMPDEBUG_PRINTF_FUNC *dump_debug_printf, void *dump_debug_file);
PVRSRV_ERROR sync_sw_dump_timeline(void *sw_timeline_obj, DUMPDEBUG_PRINTF_FUNC *dump_debug_printf,
    void *dump_debug_file);

#endif /* _PVR_SYNC_H */
