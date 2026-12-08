/*
 * MT6855 (devonn) PowerVR BXM-8-256: the small interface PVRGPU.cpp offers the DDK km port
 * (kernel/mediatek/common/gpu/pvr). PVRGPU owns the SoC side: VGPU, AOC, the MFG1 MTCMOS, MFG_TOP, the clock and
 * the MFG_RPC sleep protection; the km owns everything behind RGX_CR_*.
 */
#ifndef _IOKIT_ARM_PVRGPU_H
#define _IOKIT_ARM_PVRGPU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pvrgpu_info {
	uint64_t regs_pa;       /* RGX register bank, 0x13000000 */
	uint64_t regs_size;     /* 1 MiB */
	uintptr_t regs_va;      /* mapped uncached (device memory) by PVRGPU */
	uint64_t trusted_pa, trusted_size; /* assigned by the secure GPU firmware */
	uint32_t irq;           /* GIC SPI number (0x10d), level high */
	uint32_t clock_khz;     /* current core clock (MFGPLL or the 26 MHz sub clock) */
};

/* 0 and *info filled when PVRGPU has started (mp_pvr>=1 and the GPU powered), else -1. */
int pvrgpu_get_info(struct pvrgpu_info *info);
/* 1 = power the GPU up (the same sequence as at start), 0 = MFG1 down. 0 on success. */
int pvrgpu_set_power(int on);

#ifdef __cplusplus
}
#endif

#endif /* _IOKIT_ARM_PVRGPU_H */
