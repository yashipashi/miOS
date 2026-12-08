/*
 * pvrsrvkm on XNU: declarations shared by the OS layer files (xnu/*.c) and the kernel glue.
 */
#ifndef PVR_XNU_H
#define PVR_XNU_H

#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvrsrv_memallocflags.h"
#include "pvr_xnu_os.h"
#include "pvr_xnu_uapi.h"

struct _PVRSRV_DEVICE_NODE_;
struct _CONNECTION_DATA_;

/* osfunc_xnu.c */
PVRSRV_ERROR PVRXnuOSFuncInit(void);
enum pxk_cache PVRXnuCacheMode(PVRSRV_MEMALLOCFLAGS_T uiFlags);

/* sysconfig_xnu.c */
IMG_BOOL PVRXnuIsRegisterRange(IMG_UINT64 pa, size_t len);

#include "pvr_xnu_entry.h"

/* pvr_xnu_debug.c */
void PVRXnuLogf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* PVR_XNU_H */
