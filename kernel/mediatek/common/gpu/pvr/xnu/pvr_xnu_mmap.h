/* pvrsrvkm on XNU: one user mapping of a PMR (PMR_MMAP_DATA of this port). */
#ifndef PVR_XNU_MMAP_H
#define PVR_XNU_MMAP_H

#include "img_types.h"

struct _PMR_;

typedef struct _PVR_XNU_MMAP_REQ_ {
	IMG_UINT64 length;              /* in */
	IMG_UINT32 prot;                /* in: 1 read, 2 write */
	IMG_INT32 fixed;                /* in: MAP_FIXED at uaddr */
	IMG_UINT64 uaddr;               /* in: hint / fixed address; out: the mapping */
	void *cookie;                   /* out: pxk_user_map cookie */
	struct _PMR_ *pmr;              /* out: referenced, phys-locked */
	struct _PVR_XNU_MMAP_REQ_ *next;
} PVR_XNU_MMAP_REQ;

/* Returns the wired allocation only for PMRs created by the XNU OS-memory factory. */
void *PVRXnuOSMemBacking(struct _PMR_ *pmr);
void *PVRXnuSurfaceBacking(struct _PMR_ *pmr, int *cached);

void PVRXnuUnmapPMR(PVR_XNU_MMAP_REQ *req);

#endif
