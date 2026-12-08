/*
 * pvrsrvkm on XNU: the driver's entry points for the kernel glue (pvr_xnu_kern.c) and the host harness.
 * Plain C, no DDK types, so XNU-side code can include it.
 */
#ifndef PVR_XNU_ENTRY_H
#define PVR_XNU_ENTRY_H

#ifdef __cplusplus
extern "C" {
#endif

/* pvr_xnu_module.c */
/* skip_fw_boot: 0 = boot the firmware on first open, 1 = connect-only, 2 = initialise without firmware */
int PVRXnuDriverInit(int skip_fw_boot);
void PVRXnuDriverDeinit(void);
/* One open file of /dev/dri/renderD128 (one services connection). */
int PVRXnuOpen(void **file_priv);
void PVRXnuClose(void *file_priv);
/* ioctl: cmd as received, arg = the kernel copy of the argument. Returns an errno. */
int PVRXnuIoctl(void *file_priv, unsigned long cmd, void *arg);
/* /dev/pvr_sync */
int PVRXnuSyncOpen(void **file_priv);
int PVRXnuFenceMerge(void *first, int second_fd, const char *name, int *out_fd);
void PVRXnuSyncClose(void *file_priv);
int PVRXnuSyncIoctl(void *file_priv, unsigned long cmd, void *arg);
/* apphint_xnu.c: "Name:value" for a UINT32/BOOL AppHint */
int PVRXnuAppHintParse(const char *s);
/* pvr_xnu_debug.c: enables PVR_DBG_MESSAGE and lower */
void PVRXnuSetVerbose(int on);
/* pvr_xnu_module.c: log every bridge call */
void PVRXnuSetTrace(int on);

/* pvr_xnu_kern.c, called by PVRKM.cpp once the platform is known */
void pvr_xnu_kern_start(int skip_fw_boot);

#ifdef __cplusplus
}
#endif

#endif /* PVR_XNU_ENTRY_H */
