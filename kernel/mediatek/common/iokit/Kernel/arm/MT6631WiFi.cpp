/*
 * MT6781: memory for CONNSYS (bsd/dev/mt6631_wifi.c does the rest, in C).
 *
 * The CONNSYS MCU sees a 5 MiB DRAM window ("EMI", consys-reserve-memory on Android) at 0xF0000000 through the
 * remap register infracfg_ao 0x10001380[19:0] = PA >> 16: one physically contiguous range, below 4 GiB (the DT's
 * alloc-ranges keep it 32-bit), 16 MiB aligned like the DT asks (64 KiB, the remap granularity, as a fallback).
 * Cacheable; mt6631_wifi_emi_flush() pushes the CPU's writes out before the MCU reads them.
 * mt6631_wifi_dma_alloc(): the WFDMA rings and buffers (any contiguous range below 4 GiB; the WFDMA takes 36 bits).
 * mt6631_wifi_reserve(): both taken at boot (MTKPwrap::start), before the contiguous scanout surfaces (mi_fb_scanout=1)
 * fragment the memory below 4 GiB; boot-arg mi_wifi=0 skips it (then "wifi on" tries later, and may fail).
 * Boot-arg mi_wifi_emi=PA: the window at that physical address instead, only if all of it lies in one of the
 * memory holes XNU never manages (mi_mem4g): on spaced 0xbf000000, where Android puts it, inside its Wi-Fi hole and
 * Android's EMI MPU region 27 (AP and CONN allowed).
 */
#include <pexpert/arm64/board_config.h>

#if defined(MT6781)
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <pexpert/pexpert.h>

static IOMemoryDescriptor *gMiOSWiFiEMI;

/* Set by mt6631_wifi.c on the MT6855 (devonn), whose XNU RAM is all above 4 GiB: the EMI remap (PA >> 16 in 20 bits)
 * and the WFDMA (36-bit descriptors) reach it there; otherwise below 4 GiB, as the MT6781's DT asks. */
extern "C" { int mt6631_wifi_wide; }
static IOMemoryMap *gMiOSWiFiEMIMap;

extern "C" bool mios_pa_in_hole(uint64_t pa);      /* osfmk/arm64/arm_vm_init.c */
extern "C" void flush_dcache(vm_offset_t addr, unsigned length, boolean_t phys);

extern "C" void *
mt6631_wifi_emi_alloc(uint32_t size, uint64_t *pa)
{
	uint64_t fixed = 0;
	if (gMiOSWiFiEMI == NULL && PE_parse_boot_argn("mi_wifi_emi", &fixed, sizeof(fixed)) && fixed != 0) {
		if ((fixed & 0xffff) || !mios_pa_in_hole(fixed) || !mios_pa_in_hole(fixed + size - 1)) {
			IOLog("WIFI: mi_wifi_emi 0x%llx refused: not 64 KiB aligned inside one memory hole\n", fixed);
			return NULL;
		}
		gMiOSWiFiEMI = IOMemoryDescriptor::withPhysicalAddress(fixed, size, kIODirectionInOut);
		/* normal cacheable memory: a physical range outside the managed pages maps as device memory by default */
		gMiOSWiFiEMIMap = gMiOSWiFiEMI ? gMiOSWiFiEMI->map(kIOMapCopybackCache) : NULL;
		if (gMiOSWiFiEMIMap == NULL) {
			OSSafeReleaseNULL(gMiOSWiFiEMI);
			return NULL;
		}
		/* aligned 8-byte stores: legal whatever the mapping's attributes (bzero's DC ZVA faults on device memory) */
		volatile uint64_t *w = (volatile uint64_t *)gMiOSWiFiEMIMap->getVirtualAddress();
		for (uint32_t i = 0; i < size / 8; i++) {
			w[i] = 0;
		}
		flush_dcache((vm_offset_t)w, size, FALSE);
	}
	if (gMiOSWiFiEMIMap != NULL) {
		if (gMiOSWiFiEMI->getLength() < size) {
			return NULL;
		}
		*pa = gMiOSWiFiEMI->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
		return (void *)gMiOSWiFiEMIMap->getVirtualAddress();
	}
	if (gMiOSWiFiEMI == NULL) {
		static const uint64_t masks[] = { 0x00000000ff000000ull, 0x00000000ffff0000ull };
		static const uint64_t wide[] = { 0x0000000fff000000ull, 0x0000000fffff0000ull };
		for (unsigned i = 0; i < 2 && gMiOSWiFiEMI == NULL; i++) {
			gMiOSWiFiEMI = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
			    kIODirectionInOut | kIOMemoryPhysicallyContiguous, size, mt6631_wifi_wide ? wide[i] : masks[i]);
		}
		if (gMiOSWiFiEMI == NULL) {
			return NULL;
		}
		bzero(((IOBufferMemoryDescriptor *)gMiOSWiFiEMI)->getBytesNoCopy(), size);
		gMiOSWiFiEMI->performOperation(kIOMemoryIncoherentIOFlush, 0, size);
	}
	if (gMiOSWiFiEMI->getLength() < size) {
		return NULL;
	}
	*pa = gMiOSWiFiEMI->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
	return ((IOBufferMemoryDescriptor *)gMiOSWiFiEMI)->getBytesNoCopy();
}

/*
 * MT6855: the CONNSYS memory LK reserved (its tree's consys emi-addr, below 2 GiB, outside XNU's RAM), mapped
 * cacheable like mi_wifi_emi's window; mt6631_wifi_emi_flush() then flushes through this mapping.
 */
extern "C" void *
mt6631_wifi_emi_fixed(uint64_t pa, uint32_t size)
{
	if (gMiOSWiFiEMIMap != NULL) {
		return gMiOSWiFiEMI->getPhysicalSegment(0, NULL, kIOMemoryMapperNone) == pa &&
		       gMiOSWiFiEMI->getLength() >= size ? (void *)gMiOSWiFiEMIMap->getVirtualAddress() : NULL;
	}
	if (gMiOSWiFiEMI != NULL || (pa & 0xffff)) {
		return NULL;
	}
	gMiOSWiFiEMI = IOMemoryDescriptor::withPhysicalAddress(pa, size, kIODirectionInOut);
	gMiOSWiFiEMIMap = gMiOSWiFiEMI ? gMiOSWiFiEMI->map(kIOMapCopybackCache) : NULL;
	if (gMiOSWiFiEMIMap == NULL) {
		OSSafeReleaseNULL(gMiOSWiFiEMI);
		return NULL;
	}
	return (void *)gMiOSWiFiEMIMap->getVirtualAddress();
}

static IOBufferMemoryDescriptor *gMiOSWiFiDMA;

/* MT6855: the Wi-Fi memory LK reserved (its tree's wifi emi-addr, opened to CONN), cacheable + write-combined maps */
static IOMemoryDescriptor *gMiOSWiFiDMAFixed;
static IOMemoryMap *gMiOSWiFiDMAFixedMap, *gMiOSWiFiDMAFixedWC;

extern "C" void *
mt6631_wifi_dma_fixed(uint64_t pa, uint32_t size)
{
	if (gMiOSWiFiDMAFixedMap != NULL) {
		return gMiOSWiFiDMAFixed->getPhysicalSegment(0, NULL, kIOMemoryMapperNone) == pa &&
		       gMiOSWiFiDMAFixed->getLength() >= size ? (void *)gMiOSWiFiDMAFixedMap->getVirtualAddress() : NULL;
	}
	if (gMiOSWiFiDMA != NULL || (pa & 0xfff)) {
		return NULL;
	}
	gMiOSWiFiDMAFixed = IOMemoryDescriptor::withPhysicalAddress(pa, size, kIODirectionInOut);
	gMiOSWiFiDMAFixedMap = gMiOSWiFiDMAFixed ? gMiOSWiFiDMAFixed->map(kIOMapCopybackCache) : NULL;
	gMiOSWiFiDMAFixedWC = gMiOSWiFiDMAFixed ? gMiOSWiFiDMAFixed->createMappingInTask(kernel_task, 0,
	    kIOMapAnywhere | kIOMapWriteCombineCache, 0, 0) : NULL;
	if (gMiOSWiFiDMAFixedMap == NULL || gMiOSWiFiDMAFixedWC == NULL) {
		OSSafeReleaseNULL(gMiOSWiFiDMAFixedMap);
		OSSafeReleaseNULL(gMiOSWiFiDMAFixedWC);
		OSSafeReleaseNULL(gMiOSWiFiDMAFixed);
		return NULL;
	}
	return (void *)gMiOSWiFiDMAFixedMap->getVirtualAddress();
}

extern "C" void *
mt6631_wifi_dma_alloc(uint32_t size, uint64_t *pa)
{
	if (gMiOSWiFiDMAFixedMap != NULL) {
		if (gMiOSWiFiDMAFixed->getLength() < size) {
			return NULL;
		}
		*pa = gMiOSWiFiDMAFixed->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
		return (void *)gMiOSWiFiDMAFixedMap->getVirtualAddress();
	}
	if (gMiOSWiFiDMA == NULL) {
		gMiOSWiFiDMA = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous, size,
		    mt6631_wifi_wide ? 0x0000000ffffff000ull : 0x00000000fffff000ull);
		if (gMiOSWiFiDMA == NULL) {
			return NULL;
		}
	}
	if (gMiOSWiFiDMA->getLength() < size) {
		return NULL;
	}
	*pa = gMiOSWiFiDMA->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
	return gMiOSWiFiDMA->getBytesNoCopy();
}

#define MT6631_WIFI_EMI_SIZE      0x500000        /* EMI_SIZE and DMA_SIZE in bsd/dev/mt6631_wifi.c */
#define MT6631_WIFI_DMA_SIZE      0x48000

extern "C" void mtk_bt_boot(void);                       /* bsd/dev/mtk_bt.c: Bluetooth at boot (mi_bt_steps) */

extern "C" void
mt6631_wifi_reserve(void)
{
	uint32_t enable = 1;
	uint64_t emi = 0, dma = 0;
	PE_parse_boot_argn_alias("mi_wifi", "vivawifi", &enable, sizeof(enable));
	if (enable == 0) {
		return;
	}
	void *e = mt6631_wifi_emi_alloc(MT6631_WIFI_EMI_SIZE, &emi);
	void *d = mt6631_wifi_dma_alloc(MT6631_WIFI_DMA_SIZE, &dma);
	IOLog("WIFI: reserved EMI %s 0x%llx, DMA %s 0x%llx\n", e ? "at" : "FAILED", emi, d ? "at" : "FAILED", dma);
	mtk_bt_boot();
}

/* The DMA memory mapped write-combined (normal uncached), for the ring descriptors (mt6631_wifi.c desc()). */
static IOMemoryMap *gMiOSWiFiDMAUncached;

extern "C" void *
mt6631_wifi_dma_uncached(void)
{
	if (gMiOSWiFiDMAFixedWC != NULL) {
		return (void *)gMiOSWiFiDMAFixedWC->getVirtualAddress();
	}
	if (gMiOSWiFiDMAUncached == NULL && gMiOSWiFiDMA != NULL) {
		gMiOSWiFiDMAUncached = gMiOSWiFiDMA->createMappingInTask(kernel_task, 0,
		    kIOMapAnywhere | kIOMapWriteCombineCache, 0, 0);
	}
	return gMiOSWiFiDMAUncached ? (void *)gMiOSWiFiDMAUncached->getVirtualAddress() : NULL;
}

/* Clean + invalidate a range of the DMA memory (before the device reads it, and before the CPU reads its writes). */
extern "C" void
mt6631_wifi_dma_flush(uint32_t offset, uint32_t len)
{
	if (gMiOSWiFiDMAFixedMap != NULL) {
		flush_dcache((vm_offset_t)gMiOSWiFiDMAFixedMap->getVirtualAddress() + offset, len, FALSE);
		return;
	}
	if (gMiOSWiFiDMA != NULL) {
		gMiOSWiFiDMA->performOperation(kIOMemoryIncoherentIOFlush, offset, len);
	}
}

/* CPU writes out to DRAM (clean + invalidate) before CONNSYS reads; also before the CPU reads what it wrote. */
extern "C" void
mt6631_wifi_emi_flush(uint32_t offset, uint32_t len)
{
	if (gMiOSWiFiEMIMap != NULL) {
		/* the fixed window is outside the physmap: by its kernel mapping, not by physical address */
		flush_dcache((vm_offset_t)gMiOSWiFiEMIMap->getVirtualAddress() + offset, len, FALSE);
	} else if (gMiOSWiFiEMI != NULL) {
		gMiOSWiFiEMI->performOperation(kIOMemoryIncoherentIOFlush, offset, len);
	}
}
#endif /* MT6781 */
