/*
 * mapple: ioctl encodings. The DDK headers use _IO/_IOW/_IOR/_IOWR; on XNU these are the BSD encodings of
 * <sys/ioccom.h>, which the kernel's ioctl layer acts on (copyin for IOC_IN, copyout for IOC_OUT).
 * Linux and BSD agree on _IOWR (0xc...) and _IO, but swap the direction bits of _IOW/_IOR, so the user-side
 * bridge (android-compat `xnu` backend) must rewrite a Linux _IOW (bit 30) to BSD _IOW (bit 31) and a Linux
 * _IOR (bit 31) to BSD _IOR (bit 30) before calling ioctl(2). See mapple/gpu/powervr/KM-PORT.md.
 */
#ifndef PVR_XNU_LINUX_IOCTL_H
#define PVR_XNU_LINUX_IOCTL_H
#include <sys/ioccom.h>
#endif
