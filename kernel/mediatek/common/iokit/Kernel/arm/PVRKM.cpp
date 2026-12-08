/*
 * MT6855 (devonn): IOKit side of the PowerVR DDK km port (kernel/mediatek/common/gpu/pvr, pvrsrvkm 1.15@6133110).
 *
 * Matches the PVRGPU service once PVRGPU.cpp has powered the GPU and called registerService(). Off unless the
 * boot-arg mp_pvrkm is set: 1 = full (the firmware boots on the first open of /dev/dri/renderD128), 2 =
 * connect-only (services up and connections accepted, the firmware is never booted: for testing the bridge
 * while GPU writes to DRAM do not work, PLAN.md §7), 3 = initialise without firmware (FW memory, heaps and shaders
 * set up, META never started: userland gets as far as vkCreateDevice). mp_pvrkm_mb=N gives the km an N MiB physically contiguous
 * carve-out for an LMA heap instead of OS pages (UMA, the default).
 *
 * Interface used from PVRGPU (PVRGPU.h, owned by the PVRGPU helper): pvrgpu_get_info (register bank, its
 * uncached mapping, IRQ, clock) and pvrgpu_set_power (MFG power up/down) — the km's system layer calls the
 * latter from its pre/post power-state callbacks.
 *
 * Provides the IOKit half of the pxk_* primitives (gpu/pvr/xnu/pvr_xnu_os.h): physical memory, kernel and user
 * mappings, the interrupt, power and the platform description.
 */
#include <pexpert/arm64/board_config.h>

#if defined(MT6781)
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOInterrupts.h>
#include <pexpert/pexpert.h>

#include "PVRGPU.h"
#include "MappleSurface.h"
#include "MappleGPU.h" /* the shared IOAcceleratorES discovery superclass */
#include "../../../gpu/pvr/xnu/pvr_xnu_os.h"
#include "../../../gpu/pvr/xnu/pvr_trusted.h"
#include "../../../gpu/pvr/xnu/pvr_xnu_entry.h"

#include <sys/errno.h>

#define PVR_PHYS_LIMIT (1ull << 40)
#define PVR_PHYS_MASK ((PVR_PHYS_LIMIT - 1) & ~0xfffull)

static struct pxk_platform gPlat;
static IOService *gPVRKM;
static IOService *gIrqNub;
static int (*gLisr)(void *);
static volatile uint32_t gIrqCalls, gIrqHandled;
static void *gLisrArg;
static IOBufferMemoryDescriptor *gCarve;
static IOLock *gMapLock;
static IOService *gMetalAccelerator;

class PVRAccelerator : public IOAcceleratorES {
	OSDeclareDefaultStructors(PVRAccelerator);
};
OSDefineMetaClassAndStructors(PVRAccelerator, IOAcceleratorES);

/* kernel mappings made by pxk_map_phys, so pxk_unmap_phys can find them by address */
struct PVRMap {
	IOMemoryMap *map;
	vm_address_t va;
	PVRMap *next;
};
static PVRMap *gMaps;

struct PVRSharedSurface {
    MappleSurface *surface;
    IOMemoryDescriptor *memory;
    IOMemoryMap *mapping;
    uintptr_t address;
    size_t size;
    bool readOnly;
	volatile uint32_t refs;
};

class PVRSurfaceFence : public MappleSurfaceFence {
	OSDeclareDefaultStructors(PVRSurfaceFence);
public:
	void *value;
	void (*drop)(void *);
	int (*isIdle)(void *);
	int (*await)(void *, uint32_t);
	bool init() APPLE_KEXT_OVERRIDE { return OSObject::init(); }
	bool idle() APPLE_KEXT_OVERRIDE { return isIdle(value) != 0; }
	IOReturn wait(uint32_t ms) APPLE_KEXT_OVERRIDE {
		int result = await(value, ms);
		return result == 0 ? kIOReturnSuccess : (result == ETIMEDOUT ? kIOReturnTimeout : kIOReturnError);
	}
	void free() APPLE_KEXT_OVERRIDE { if (value) drop(value); MappleSurfaceFence::free(); }
};
OSDefineMetaClassAndStructors(PVRSurfaceFence, MappleSurfaceFence);

class PVRKM : public IOService {
	OSDeclareDefaultStructors(PVRKM);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	static void interrupt(OSObject *target, void *refCon, IOService *nub, int source);
};

OSDefineMetaClassAndStructors(PVRKM, IOService);

void
PVRKM::interrupt(OSObject *target __unused, void *refCon __unused, IOService *nub __unused, int source __unused)
{
	__atomic_add_fetch(&gIrqCalls, 1, __ATOMIC_RELAXED);
	if (gLisr && gLisr(gLisrArg)) {
		__atomic_add_fetch(&gIrqHandled, 1, __ATOMIC_RELAXED);
	}
}

static IOBufferMemoryDescriptor *
allocDeviceBuffer(size_t length, IOOptionBits options)
{
	IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | options, length, PVR_PHYS_MASK);
	if (!buffer) {
		return NULL;
	}
	/* A system mapper can apply the mask to I/O addresses. The GPU uses the
	 * physical segments. kIOMemoryMapperNone belongs on this query: passing it
	 * to the constructor would also set a bit in kIOMapCacheMask. */
	for (size_t offset = 0; offset < length;) {
		IOByteCount span = 0;
		uint64_t pa = buffer->getPhysicalSegment(offset, &span, kIOMemoryMapperNone);
		if (span > length - offset) {
			span = length - offset;
		}
		if (!pa || !span || pa >= PVR_PHYS_LIMIT || span > PVR_PHYS_LIMIT - pa) {
			buffer->release();
			return NULL;
		}
		offset += span;
	}
	return buffer;
}

bool
PVRKM::start(IOService *provider)
{
	uint32_t mode = 0, mb = 0;
	struct pvrgpu_info info;

	PE_parse_boot_argn("mp_pvrkm", &mode, sizeof(mode));
	if (mode != 1 || !IOService::start(provider)) {
		return false;
	}
	if (pvrgpu_get_info(&info) != 0 || info.regs_va == 0 || !info.trusted_pa || !info.trusted_size) {
		IOLog("PVRKM: PVRGPU has no powered GPU (mp_pvr?): km not started\n");
		return false;
	}
	gMapLock = IOLockAlloc();
	gPlat.reg_pa = info.regs_pa;
	gPlat.reg_size = info.regs_size;
	gPlat.reg_va = (volatile void *)info.regs_va;
	gPlat.trusted_pa = info.trusted_pa;
	gPlat.trusted_size = info.trusted_size;
	gPlat.irq = info.irq;
	gPlat.core_clock_hz = info.clock_khz * 1000;
	gPlat.client_page_shift = PAGE_SHIFT;
	uint32_t guest4k = 0;
	if (PE_parse_boot_argn("mp_4k", &guest4k, sizeof(guest4k)) && guest4k == 1) {
		gPlat.client_page_shift = 12;
		IOLog("PVRKM: 4 KiB Android/DDK pages over 16 KiB native allocations\n");
	}
	uint32_t apm = 0;
	if (PE_parse_boot_argn("mp_apm", &apm, sizeof(apm))) {
		if (apm < 3 || apm > 100) {
			IOLog("PVRKM: mp_apm must be 3..100 ms; using factory timing\n");
		} else {
			gPlat.active_pm_latency_ms = apm;
			IOLog("PVRKM: firmware idle-to-power-down delay %u ms\n", apm);
		}
	}
	gPlat.os_device = this;

	PE_parse_boot_argn("mp_pvrkm_mb", &mb, sizeof(mb));
	for (; mb >= 16; mb /= 2) {
		gCarve = allocDeviceBuffer((vm_size_t)mb << 20,
		    kIOMemoryHostPhysicallyContiguous | kIOMapWriteCombineCache);
		if (gCarve) {
			bzero(gCarve->getBytesNoCopy(), gCarve->getLength());
			gPlat.carve_pa = gCarve->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
			gPlat.carve_size = gCarve->getLength();
			break;
		}
	}
	/* the interrupt belongs to the ADT rgx node, PVRGPU's provider */
	gIrqNub = provider->getProvider();
	gPVRKM = this;
	IOLog("PVRKM: regs %llx (va %lx) irq %u clock %u kHz, %s\n", info.regs_pa, (unsigned long)info.regs_va,
	    info.irq, info.clock_khz, gPlat.carve_size ? "LMA carve-out" : "UMA (OS pages)");
	pvr_xnu_kern_start(0);
	registerService();

	return true;
}

extern "C" {

int pxk_metal_publish(void)
{
	if (gMetalAccelerator) return 0;
	if (!gPVRKM) return ENODEV;
	PVRAccelerator *accelerator = new PVRAccelerator;
	if (!accelerator || !accelerator->init()) { if (accelerator) accelerator->release(); return ENOMEM; }
	accelerator->setProperty("MetalPluginName", "MapplePVRMetal");
	accelerator->setProperty("MetalPluginClassName", "MPVRDevice");
	accelerator->setProperty("IOClass", "PVRAccelerator");
	accelerator->setProperty("model", "PowerVR BXM-8-256");
	if (!accelerator->attach(gPVRKM)) { accelerator->release(); return EIO; }
	if (!accelerator->start(gPVRKM)) { accelerator->detach(gPVRKM); accelerator->release(); return EIO; }
	gMetalAccelerator = accelerator;
	accelerator->registerService();
	IOLog("PVRKM: IOAcceleratorES published (MapplePVRMetal)\n");
	return 0;
}

int
pxk_platform_get(struct pxk_platform *p)
{
	if (gPVRKM == NULL) {
		return -1;
	}
	*p = gPlat;
	return 0;
}

unsigned pxk_client_page_shift(void)
{
	return gPlat.client_page_shift == 12 ? 12 : PAGE_SHIFT;
}

int
pxk_irq_install(int (*lisr)(void *), void *arg)
{
	if (gIrqNub == NULL) {
		return -1;
	}
	gLisr = lisr;
	gLisrArg = arg;
	if (gIrqNub->registerInterrupt(0, gPVRKM, PVRKM::interrupt, NULL) != kIOReturnSuccess ||
	    gIrqNub->enableInterrupt(0) != kIOReturnSuccess) {
		IOLog("PVRKM: interrupt 0 of the rgx node not registered\n");
		gLisr = NULL;
		return -1;
	}
	return 0;
}

void
pxk_irq_uninstall(void)
{
	if (gIrqNub && gLisr) {
		gIrqNub->disableInterrupt(0);
		gIrqNub->unregisterInterrupt(0);
	}
	gLisr = NULL;
}

void
pxk_irq_stats(uint32_t *calls, uint32_t *handled)
{
	*calls = gIrqCalls;
	*handled = gIrqHandled;
}

int
pxk_gpu_power(int on)
{
	return pvrgpu_set_power(on);
}

uint64_t
pxk_ram_size(void)
{
	return max_mem;
}

static IOOptionBits
cacheOption(enum pxk_cache c)
{
	switch (c) {
	case PXK_CACHE_CACHED: return kIOMapDefaultCache;
	case PXK_CACHE_WC: return kIOMapWriteCombineCache;
	default: return kIOMapInhibitCache;
	}
}

void *
pxk_map_phys(uint64_t pa, size_t len, enum pxk_cache cache)
{
	if (!pxk_td_cpu_map_permitted(gPlat.trusted_pa,gPlat.trusted_size,pa,len,PAGE_SHIFT)) return NULL;
	/* User mappings of LMA pages are WC. Reuse the carve-out's WC kernel mapping. */
	if (gCarve && pa >= gPlat.carve_pa && pa - gPlat.carve_pa < gPlat.carve_size) {
		uint64_t offset = pa - gPlat.carve_pa;
		if (len > gPlat.carve_size - offset) {
			return NULL;
		}
		return (char *)gCarve->getBytesNoCopy() + offset;
	}
	/* the register bank is already mapped (device memory) by PVRGPU */
	if (pa >= gPlat.reg_pa && pa + len <= gPlat.reg_pa + gPlat.reg_size && gPlat.reg_va) {
		return (void *)((uintptr_t)gPlat.reg_va + (pa - gPlat.reg_pa));
	}
	IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress((IOPhysicalAddress)pa, len, kIODirectionInOut);
	if (md == NULL) {
		return NULL;
	}
	IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | cacheOption(cache));
	md->release();
	if (map == NULL) {
		return NULL;
	}
	PVRMap *m = IONew(PVRMap, 1);
	m->map = map;
	m->va = (vm_address_t)map->getVirtualAddress();
	IOLockLock(gMapLock);
	m->next = gMaps;
	gMaps = m;
	IOLockUnlock(gMapLock);
	return (void *)m->va;
}

int
pxk_unmap_phys(void *va, size_t len __unused)
{
	if (gCarve && (uintptr_t)va - (uintptr_t)gCarve->getBytesNoCopy() < gPlat.carve_size) {
		return 0;
	}
	if ((uintptr_t)va >= (uintptr_t)gPlat.reg_va && (uintptr_t)va < (uintptr_t)gPlat.reg_va + gPlat.reg_size) {
		return 0;
	}
	PVRMap *m = NULL;
	IOLockLock(gMapLock);
	for (PVRMap **pp = &gMaps; *pp; pp = &(*pp)->next) {
		if ((*pp)->va == (vm_address_t)va) {
			m = *pp;
			*pp = m->next;
			break;
		}
	}
	IOLockUnlock(gMapLock);
	if (m == NULL) {
		return -1;
	}
	m->map->release();
	IODelete(m, PVRMap, 1);
	return 0;
}

void *
pxk_contig_alloc(size_t len, uint64_t *pa, void **cookie)
{
	IOBufferMemoryDescriptor *b = allocDeviceBuffer(len, kIOMemoryHostPhysicallyContiguous);
	if (b == NULL) {
		return NULL;
	}
	bzero(b->getBytesNoCopy(), len);
	*pa = b->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
	*cookie = b;
	return b->getBytesNoCopy();
}

void
pxk_contig_free(void *cookie)
{
	((IOBufferMemoryDescriptor *)cookie)->release();
}

void *
pxk_pages_alloc(size_t len, enum pxk_cache cache, void **kva)
{
	if (cache != PXK_CACHE_WC && cache != PXK_CACHE_CACHED) {
		return NULL;
	}
	/* A same-task map can reuse getBytesNoCopy() irrespective of its requested
	 * cache mode. Set the mode on the backing allocation before publishing it. */
	IOBufferMemoryDescriptor *b = allocDeviceBuffer(len, cacheOption(cache));
	if (b == NULL) {
		return NULL;
	}
	bzero(b->getBytesNoCopy(), len);
	*kva = b->getBytesNoCopy();
	return b;
}

uint64_t
pxk_pages_phys(void *cookie, size_t offset)
{
	return ((IOMemoryDescriptor *)cookie)->getPhysicalSegment(offset, NULL, kIOMemoryMapperNone);
}

void *
pxk_surface_acquire(uint32_t id, uint64_t *size, void **kva, int *cached)
{
	MappleSurface *s = mapple_surface_copy(id);
	if (!s) return NULL;
	if (!s->memory || !s->allocSize || (s->allocSize & PAGE_MASK) ||
	    s->memory->getLength() < s->allocSize || s->memory->prepare() != kIOReturnSuccess) {
		s->release();
		return NULL;
	}
	uintptr_t address = s->kernelAddress();
	PVRSharedSurface *m = address ? IONew(PVRSharedSurface, 1) : NULL;
	if (!m) {
		s->memory->complete();
		s->release();
		return NULL;
	}
	m->surface = s;
    m->memory = s->memory; m->mapping = NULL; m->address = address;
    m->size = s->allocSize; m->readOnly = false;
	m->refs = 1;
	*size = s->allocSize;
	*kva = (void *)address;
	*cached = s->mapCache != kIOMapWriteCombineCache;
	return m;
}

void *pxk_user_memory_acquire(uint64_t address, uint64_t length, int read_only, void **kva)
{
    if (!address || !length || (address & PAGE_MASK) || (length & PAGE_MASK) ||
        address + length < address || length > (512ull << 20)) return NULL;
    IODirection direction = read_only ? kIODirectionOut : kIODirectionInOut;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(address, length,
        direction | kIOMemoryTypeVirtual64, current_task());
    if (!md) return NULL;
    if (md->prepare(direction) != kIOReturnSuccess) { md->release(); return NULL; }
    IOMemoryMap *map = md->createMappingInTask(kernel_task, 0,
        kIOMapAnywhere | (read_only ? kIOMapReadOnly : 0));
    if (!map || !map->getAddress()) {
        if (map) map->release(); md->complete(direction); md->release(); return NULL;
    }
    for (size_t offset = 0; offset < length;) {
        IOByteCount span = 0;
        uint64_t pa = md->getPhysicalSegment(offset, &span, kIOMemoryMapperNone);
        size_t bytes = span < length - offset ? span : length - offset;
        if (!pa || !bytes || pa >= PVR_PHYS_LIMIT || bytes > PVR_PHYS_LIMIT - pa) {
            map->release(); md->complete(direction); md->release(); return NULL;
        }
        offset += bytes;
    }
    PVRSharedSurface *m = IONew(PVRSharedSurface, 1);
    if (!m) { map->release(); md->complete(direction); md->release(); return NULL; }
    m->surface = NULL; m->memory = md; m->mapping = map; m->address = map->getAddress();
    m->size = length; m->readOnly = read_only != 0; m->refs = 1;
    *kva = (void *)m->address;
    pxk_dcache_clean(*kva, length);
    return m;
}

int pxk_surface_read_only(void *cookie) { return ((PVRSharedSurface *)cookie)->readOnly; }

void pxk_surface_retain(void *cookie)
{
	PVRSharedSurface *m = (PVRSharedSurface *)cookie;
	__atomic_fetch_add(&m->refs, 1, __ATOMIC_RELAXED);
}

void pxk_surface_release(void *cookie)
{
	PVRSharedSurface *m = (PVRSharedSurface *)cookie;
	if (__atomic_sub_fetch(&m->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (m->surface) {
        m->memory->complete(); m->surface->release();
    } else {
        m->mapping->release();
        m->memory->complete(m->readOnly ? kIODirectionOut : kIODirectionInOut);
        m->memory->release();
    }
	IODelete(m, PVRSharedSurface, 1);
}

uint64_t pxk_surface_phys(void *cookie, size_t offset)
{
	PVRSharedSurface *m = (PVRSharedSurface *)cookie;
	return m->memory->getPhysicalSegment(offset, NULL, kIOMemoryMapperNone);
}

void *pxk_surface_descriptor(void *cookie)
{
	return ((PVRSharedSurface *)cookie)->memory;
}

void pxk_surface_before_read(void *cookie)
{
	PVRSharedSurface *m = (PVRSharedSurface *)cookie;
    if (m->surface) mapple_surface_before_device_read(m->surface);
    else pxk_dcache_clean((void *)m->address, m->size);
}

int pxk_surface_seed_bump(uint32_t id)
{
	MappleSurface *s = mapple_surface_copy(id);
	if (!s) return ENOENT;
	mapple_surface_seed_bump(s);
	s->release();
	return 0;
}

void pxk_surface_wrote(void *cookie)
{
	PVRSharedSurface *m = (PVRSharedSurface *)cookie;
    if (m->surface) mapple_surface_device_wrote(m->surface);
    else if (!m->readOnly) pxk_dcache_flush((void *)m->address, m->size);
}

/* A dma-buf's first import may explicitly request initialization, as gralloc
 * does for its metadata. Retain the fd's access promise and wait for actual
 * producer completion before changing any byte. Reimports never call this. */
enum pxk_zero_result pxk_surface_zero(void *cookie)
{
    PVRSharedSurface *m = (PVRSharedSurface *)cookie;
    if (m->readOnly) return PXK_ZERO_READ_ONLY;
    if (m->surface) {
        IOReturn waited = mapple_gpu_surface_wait(m->surface, 5000);
        if (waited != kIOReturnSuccess) return waited == kIOReturnTimeout ? PXK_ZERO_TIMEOUT : PXK_ZERO_FAILED;
        mapple_surface_before_cpu_access(m->surface);
    }
    bzero((void *)m->address, m->size);
    pxk_dcache_clean((void *)m->address, m->size);
    if (m->surface) mapple_surface_cpu_wrote(m->surface);
    return PXK_ZERO_OK;
}

int pxk_surface_set_fence(void *cookie, void *value,
    void (*hold)(void *), void (*drop)(void *),
    int (*idle)(void *), int (*wait)(void *, uint32_t))
{
    if (!((PVRSharedSurface *)cookie)->surface) return ENOTSUP;
	PVRSurfaceFence *f = new PVRSurfaceFence;
	if (!f || !f->init()) { if (f) f->release(); return ENOMEM; }
	hold(value);
	f->value = value; f->drop = drop; f->isIdle = idle; f->await = wait;
	IOReturn result = mapple_surface_set_fence(((PVRSharedSurface *)cookie)->surface, f, 5000);
	f->release();
	return result == kIOReturnSuccess ? 0 : (result == kIOReturnTimeout ? ETIMEDOUT : EIO);
}

void
pxk_pages_free(void *cookie)
{
	((IOBufferMemoryDescriptor *)cookie)->release();
}

/* The physical pages of a PMR into the calling task: one descriptor over the (coalesced) ranges. */
int
pxk_user_map(void *backing, size_t length, const uint64_t *pa, uint32_t npages, uint32_t page_shift, enum pxk_cache cache, int writable,
    int fixed, uint64_t *uaddr, void **cookie)
{
	if (!pa || !npages || !length || page_shift >= 63) return EINVAL;
	if (backing) {
		/* Keep VM ownership and cache attributes of the original wired allocation. The PMR
		 * factory authenticates this descriptor, and the caller holds its physical lock. */
		IOMemoryDescriptor *buffer = (IOMemoryDescriptor *)backing;
		const size_t mapped = round_page(length);
		if (mapped < length || mapped > buffer->getLength()) return EINVAL;
		for (size_t off = 0; off < mapped;) {
			IOByteCount span = 0;
			uint64_t phys = buffer->getPhysicalSegment(off, &span, kIOMemoryMapperNone);
			size_t bytes = span < mapped - off ? span : mapped - off;
			if (!phys || !bytes || !pxk_td_cpu_map_permitted(gPlat.trusted_pa,
			    gPlat.trusted_size, phys, bytes, PAGE_SHIFT)) return EACCES;
			off += bytes;
		}
		/* mmap creates an independent VMA. Sharing IOKit's cached address
		 * between render connections lets one connection's close invalidate
		 * the other's still-live mapping and confuses address-based munmap. */
		IOOptionBits options = kIOMapUnique | cacheOption(cache) | (writable ? 0 : kIOMapReadOnly) |
		    (fixed ? 0 : kIOMapAnywhere);
		IOMemoryMap *map = buffer->createMappingInTask(current_task(), *uaddr, options, 0, mapped);
		if (!map) return ENOMEM;
		*uaddr = map->getAddress();
		*cookie = map;
		return 0;
	}
	for (uint32_t i = 0; i < npages; i++) {
		if (!pxk_td_cpu_map_permitted(gPlat.trusted_pa,gPlat.trusted_size,pa[i],1ull << page_shift,PAGE_SHIFT)) return EACCES;
	}
	IOAddressRange *r = IONew(IOAddressRange, npages);
	uint32_t n = 0;
	uint64_t psz = 1ull << page_shift;
	if (r == NULL) {
		return ENOMEM;
	}
	for (uint32_t i = 0; i < npages; i++) {
		if (n && r[n - 1].address + r[n - 1].length == pa[i]) {
			r[n - 1].length += psz;
		} else {
			r[n].address = pa[i];
			r[n].length = psz;
			n++;
		}
	}
	IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRanges(r, n,
	    kIODirectionInOut | kIOMemoryTypePhysical64, NULL);
	IODelete(r, IOAddressRange, npages);
	if (md == NULL) {
		return ENOMEM;
	}
	IOOptionBits opts = kIOMapUnique | cacheOption(cache) | (writable ? 0 : kIOMapReadOnly) | (fixed ? 0 : kIOMapAnywhere);
	IOMemoryMap *map = md->createMappingInTask(current_task(), (mach_vm_address_t)*uaddr, opts);
	md->release();
	if (map == NULL) {
		return ENOMEM;
	}
	*uaddr = map->getAddress();
	*cookie = map;
	return 0;
}

void
pxk_user_unmap(void *cookie)
{
	((IOMemoryMap *)cookie)->release();
}

} /* extern "C" */

#endif /* MT6781 */
