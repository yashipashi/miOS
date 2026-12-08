/*
 * mapple: force-included (through config_kernel_xnu.h) before every DDK translation unit of the XNU port.
 * Only macros and plain-C declarations that the DDK expects the OS environment to supply; nothing from XNU's
 * own headers, so that the DDK sources see the same namespace in the kernel and in the host harness.
 */
#ifndef PVR_XNU_PRELUDE_H
#define PVR_XNU_PRELUDE_H

#include <stdarg.h>
#include <stddef.h>

/* CPU page size: 16 KiB on arm64 XNU (and on the macOS arm64 host). The GPU MMU keeps its own 4 KiB pages. */
#ifndef PAGE_SHIFT
#define PAGE_SHIFT 14
#endif
#ifndef PAGE_SIZE
#define PAGE_SIZE (1UL << PAGE_SHIFT)
#endif

/* Linux env provides these lock variants without memory accounting (lock.h only maps them for INTEGRITY). */
#define OSLockCreateNoStats  OSLockCreate
#define OSLockDestroyNoStats OSLockDestroy

/* libkern (kernel) / libc (host) */
int vsnprintf(char *, size_t, const char *, va_list);
int snprintf(char *, size_t, const char *, ...);

/* MediaTek's DDK edits reference this flag (force debug dumps to the kernel log); defined in pvr_xnu_debug.c. */
extern _Bool g_bForce_klog;

#endif /* PVR_XNU_PRELUDE_H */
