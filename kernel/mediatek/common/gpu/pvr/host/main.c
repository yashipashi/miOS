/*
 * pvrsrvkm host harness: drives the km (DDK 1.15 services + the XNU OS layer, hardware stubbed by
 * pvr_xnu_host.c) through the same entry points the XNU character device uses (PVRXnuOpen / PVRXnuIoctl), with
 * the exact SRVCORE CONNECT the stock libsrv_um sends (android-compat mock capture, INVENTORY.md §1a).
 * Exit status 0 = every check passed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_bridge.h"
#include "common_srvcore_bridge.h"
#include "common_mm_bridge.h"
#include "pvrsrv_memallocflags.h"
#include "pvrsrv.h"
#include "osfunc.h"

#include "pvr_xnu.h"

extern int g_host_verbose;
extern void pvr_host_set_page_order(const unsigned *order, size_t count);
extern int pvr_host_test_descriptors(void);
extern int pvr_host_mapping_has_cache(void *address, enum pxk_cache expected);
static int g_fail;

#define CHECK(cond, ...) do { if (cond) { printf("ok   "); } else { printf("FAIL "); g_fail = 1; } printf(__VA_ARGS__); printf("\n"); } while (0)

static int
bridge(void *f, unsigned group, unsigned fn, void *in, unsigned insz, void *out, unsigned outsz)
{
	struct pvr_xnu_srvkm_cmd c = {
		.bridge_id = group, .bridge_func_id = fn,
		.in_data_ptr = (uintptr_t)in, .out_data_ptr = (uintptr_t)out,
		.in_data_size = insz, .out_data_size = outsz,
	};
	return PVRXnuIoctl(f, PVR_XNU_DRM_IOCTL_SRVKM_CMD, &c);
}

static void test_pmr_page_layout(void *file)
{
	static const struct {
		unsigned order[8], shift;
		PVRSRV_ERROR expected;
		const char *description;
	} cases[] = {
		{ {4,5,6,7,0,1,2,3}, 16, PVRSRV_OK, "two individually aligned 64 KiB runs in reverse order" },
		{ {0,1,2,3,4,6,5,7}, 16, PVRSRV_ERROR_PMR_INCOMPATIBLE_CONTIGUITY, "a hole inside the second 64 KiB page" },
		{ {1,2,3,0,4,5,6,7}, 16, PVRSRV_ERROR_PMR_INCOMPATIBLE_CONTIGUITY, "a 16 KiB-aligned start on a 64 KiB request" },
		{ {0,1,2,3,4,6,5,7}, 14, PVRSRV_OK, "independent 16 KiB pages" },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		IMG_UINT32 index = 0;
		PVRSRV_BRIDGE_IN_PHYSMEMNEWRAMBACKEDPMR in = {
			.uiSize = 131072, .uiChunkSize = 131072, .ui32NumPhysChunks = 1, .ui32NumVirtChunks = 1,
			.pui32MappingTable = &index, .ui32Log2PageSize = cases[i].shift,
			.uiFlags = PVRSRV_MEMALLOCFLAG_UNCACHED_WC | PVRSRV_MEMALLOCFLAG_GPU_READABLE,
			.puiAnnotation = "layout", .ui32AnnotationLength = 7, .ui32PID = 1,
		};
		PVRSRV_BRIDGE_OUT_PHYSMEMNEWRAMBACKEDPMR out = { 0 };
		pvr_host_set_page_order(cases[i].order, 8);
		int error = bridge(file, PVRSRV_BRIDGE_MM, PVRSRV_BRIDGE_MM_PHYSMEMNEWRAMBACKEDPMR,
		    &in, sizeof(in), &out, sizeof(out));
		CHECK(error == 0 && out.eError == cases[i].expected &&
		    ((out.hPMRPtr != NULL) == (out.eError == PVRSRV_OK)),
		    "UMA PMR with %s -> %s", cases[i].description, PVRSRVGetErrorString(out.eError));
		if (out.hPMRPtr) {
			PVRSRV_BRIDGE_IN_PMRUNREFUNLOCKPMR unref = { .hPMR = out.hPMRPtr };
			PVRSRV_BRIDGE_OUT_PMRUNREFUNLOCKPMR result = { 0 };
			error = bridge(file, PVRSRV_BRIDGE_MM, PVRSRV_BRIDGE_MM_PMRUNREFUNLOCKPMR,
			    &unref, sizeof(unref), &result, sizeof(result));
			CHECK(!error && result.eError == PVRSRV_OK, "release the validated PMR");
		}
		pvr_host_set_page_order(NULL, 0);
	}
}

static void test_guest_page_maps(void *file)
{
    if (pxk_client_page_shift() != 12) return;
    const unsigned sizes[] = {4096, 8192, 12288, 20480};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        IMG_UINT32 index = 0;
        PVRSRV_BRIDGE_IN_PHYSMEMNEWRAMBACKEDPMR in = {
            .uiSize = sizes[i], .uiChunkSize = sizes[i], .ui32NumPhysChunks = 1, .ui32NumVirtChunks = 1,
            .pui32MappingTable = &index, .ui32Log2PageSize = 12,
            .uiFlags = PVRSRV_MEMALLOCFLAG_UNCACHED_WC | PVRSRV_MEMALLOCFLAG_CPU_READABLE |
                PVRSRV_MEMALLOCFLAG_CPU_WRITEABLE | PVRSRV_MEMALLOCFLAG_GPU_READABLE |
                PVRSRV_MEMALLOCFLAG_GPU_WRITEABLE | PVRSRV_MEMALLOCFLAG_ZERO_ON_ALLOC,
            .puiAnnotation = "guest-page", .ui32AnnotationLength = 11, .ui32PID = 1,
        };
        PVRSRV_BRIDGE_OUT_PHYSMEMNEWRAMBACKEDPMR out = {0};
        int e = bridge(file, PVRSRV_BRIDGE_MM, PVRSRV_BRIDGE_MM_PHYSMEMNEWRAMBACKEDPMR,
            &in, sizeof(in), &out, sizeof(out));
        CHECK(!e && out.eError == PVRSRV_OK && out.hPMRPtr, "4 KiB guest PMR of %u bytes", sizes[i]);
        if (e || out.eError) continue;
        struct mapple_pvr_mmap m = {.fd = -1, .offset = (uint64_t)(uintptr_t)out.hPMRPtr << 12,
            .pad = 12, .length = sizes[i], .prot = 3, .flags = 1};
        e = PVRXnuIoctl(file, MAPPLE_PVR_MMAP, &m);
        CHECK(!e && m.addr, "explicit 4 KiB handle unit maps logical size %u", sizes[i]);
        if (!e) {
            volatile uint32_t *words = (volatile uint32_t *)(uintptr_t)m.addr;
            unsigned last = sizes[i] / 4 - 1;
            CHECK(!words[0] && !words[last], "guest PMR boundary words zeroed");
            words[0] = 0x1234abcd; words[last] = 0xfeed4321;
            CHECK(words[0] == 0x1234abcd && words[last] == 0xfeed4321, "guest PMR boundary writes independent");
            struct mapple_pvr_munmap u = {.addr = m.addr, .length = sizes[i]};
            CHECK(!PVRXnuIoctl(file, MAPPLE_PVR_MUNMAP, &u), "unmap guest PMR");
        }
        m.addr = 0; m.length = sizes[i] + 1;
        CHECK(PVRXnuIoctl(file, MAPPLE_PVR_MMAP, &m) != 0, "refuse mapping beyond logical PMR size");
        m.length = sizes[i]; m.pad = 13;
        CHECK(PVRXnuIoctl(file, MAPPLE_PVR_MMAP, &m) != 0, "refuse an unsupported handle page unit");
        PVRSRV_BRIDGE_IN_PMRUNREFUNLOCKPMR unref = {.hPMR = out.hPMRPtr};
        PVRSRV_BRIDGE_OUT_PMRUNREFUNLOCKPMR result = {0};
        e = bridge(file, PVRSRV_BRIDGE_MM, PVRSRV_BRIDGE_MM_PMRUNREFUNLOCKPMR,
            &unref, sizeof(unref), &result, sizeof(result));
        CHECK(!e && !result.eError, "release guest PMR");
    }
}

int
main(int argc, char **argv)
{
	void *f = NULL;
	int e;
	g_host_verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
	/* -fw: full device initialise (firmware load, FW heaps, MMU, start) against the fake registers; it must get
	 * as far as waiting for the firmware, which never answers here. */
	if (argc > 1 && strcmp(argv[1], "-fw") == 0) {
		e = PVRXnuDriverInit(0);
		CHECK(e == 0, "PVRXnuDriverInit(full) -> %d", e);
		e = PVRXnuOpen(&f);
		printf("open with firmware boot -> %d (expected ENODEV: no GPU behind the fake registers)\n", e);
		return g_fail;
	}

	/* 1. driver + device (firmware boot skipped: no GPU here) */
	e = PVRXnuDriverInit(1);
	CHECK(e == 0, "PVRXnuDriverInit -> %d", e);
	if (e) {
		return 1;
	}

	CHECK(pvr_host_test_descriptors() == 0, "native descriptor lifecycle and timeline holds");

	/* 2. open = PVRSRVCommonConnectionConnect */
	e = PVRXnuOpen(&f);
	CHECK(e == 0 && f, "open renderD128 -> %d", e);
	if (e) {
		return 1;
	}

	/* 3. DRM_IOCTL_VERSION: libsrv_um wants the name "pvr" */
	{
		char name[16] = { 0 }, date[16] = { 0 }, desc[64] = { 0 };
		struct pvr_xnu_drm_version v = {
			.name_len = sizeof(name) - 1, .name = (uintptr_t)name,
			.date_len = sizeof(date) - 1, .date = (uintptr_t)date,
			.desc_len = sizeof(desc) - 1, .desc = (uintptr_t)desc,
		};
		e = PVRXnuIoctl(f, PVR_XNU_DRM_IOCTL_VERSION, &v);
		CHECK(e == 0 && strcmp(name, "pvr") == 0, "DRM_IOCTL_VERSION (0x%lx) -> %d: %s %d.%d.%d '%s' %s",
		    (unsigned long)PVR_XNU_DRM_IOCTL_VERSION, e, name, v.version_major, v.version_minor,
		    v.version_patchlevel, desc, date);
	}
	/* 4. DRM_IOCTL_SET_VERSION query (-1) */
	{
		struct pvr_xnu_drm_set_version sv = { -1, -1, -1, -1 };
		e = PVRXnuIoctl(f, PVR_XNU_DRM_IOCTL_SET_VERSION, &sv);
		CHECK(e == 0 && sv.drm_di_major == 1, "DRM_IOCTL_SET_VERSION (0x%lx) -> %d: di %d.%d dd %d.%d",
		    (unsigned long)PVR_XNU_DRM_IOCTL_SET_VERSION, e, sv.drm_di_major, sv.drm_di_minor, sv.drm_dd_major,
		    sv.drm_dd_minor);
	}
	/* 5. SRVCORE CONNECT, exactly as libsrv_um 1.15@6133110 */
	{
		PVRSRV_BRIDGE_IN_CONNECT in = {
			.ui32ClientBuildOptions = 0x80000010, .ui32ClientDDKBuild = 6133110,
			.ui32ClientDDKVersion = 0x0001000f, .ui32Flags = 0x20,
		};
		PVRSRV_BRIDGE_OUT_CONNECT out;
		memset(&out, 0xee, sizeof(out));
		e = bridge(f, PVRSRV_BRIDGE_SRVCORE, PVRSRV_BRIDGE_SRVCORE_CONNECT, &in, sizeof(in), &out, sizeof(out));
		CHECK(e == 0 && out.eError == PVRSRV_OK,
		    "PVR_SRVKM_CMD (0x%lx) SRVCORE/CONNECT in %zu out %zu -> ioctl %d, eError %d (%s), BVNC %llx, caps %x, arch %u",
		    (unsigned long)PVR_XNU_DRM_IOCTL_SRVKM_CMD, sizeof(in), sizeof(out), e, out.eError,
		    PVRSRVGetErrorString(out.eError), (unsigned long long)out.ui64PackedBvnc, out.ui32CapabilityFlags,
		    out.ui8KernelArch);
	}
	/* 6. a client without SUPPORT_RGX (km has an option the client lacks) must be refused */
	{
		void *f2 = NULL;
		PVRSRV_BRIDGE_IN_CONNECT in = {
			.ui32ClientBuildOptions = 0x80000000, .ui32ClientDDKBuild = 6133110,
			.ui32ClientDDKVersion = 0x0001000f, .ui32Flags = 0x20,
		};
		PVRSRV_BRIDGE_OUT_CONNECT out = { 0 };
		PVRXnuOpen(&f2);
		e = bridge(f2, PVRSRV_BRIDGE_SRVCORE, PVRSRV_BRIDGE_SRVCORE_CONNECT, &in, sizeof(in), &out, sizeof(out));
		CHECK(e == 0 && out.eError != PVRSRV_OK, "CONNECT with client options 0x80000000 refused: eError %d (%s)",
		    out.eError, PVRSRVGetErrorString(out.eError));
		PVRXnuClose(f2);
	}
	/* 7. global event object: acquire, open, wait with timeout (nothing signals: expect TIMEOUT), close */
	{
		PVRSRV_BRIDGE_IN_ACQUIREGLOBALEVENTOBJECT gin = { 0 };
		PVRSRV_BRIDGE_OUT_ACQUIREGLOBALEVENTOBJECT gout = { 0 };
		e = bridge(f, PVRSRV_BRIDGE_SRVCORE, PVRSRV_BRIDGE_SRVCORE_ACQUIREGLOBALEVENTOBJECT, &gin, 0 /* empty struct */,
		    &gout, sizeof(gout));
		CHECK(e == 0 && gout.eError == PVRSRV_OK, "ACQUIREGLOBALEVENTOBJECT -> %d/%d handle %p", e, gout.eError,
		    gout.hGlobalEventObject);
		PVRSRV_BRIDGE_IN_EVENTOBJECTOPEN oin = { .hEventObject = gout.hGlobalEventObject };
		PVRSRV_BRIDGE_OUT_EVENTOBJECTOPEN oout = { 0 };
		e = bridge(f, PVRSRV_BRIDGE_SRVCORE, PVRSRV_BRIDGE_SRVCORE_EVENTOBJECTOPEN, &oin, sizeof(oin), &oout,
		    sizeof(oout));
		CHECK(e == 0 && oout.eError == PVRSRV_OK, "EVENTOBJECTOPEN -> %d/%d", e, oout.eError);
		PVRSRV_BRIDGE_IN_EVENTOBJECTWAITTIMEOUT win = { .hOSEventKM = oout.hOSEvent, .ui64uiTimeoutus = 20000 };
		PVRSRV_BRIDGE_OUT_EVENTOBJECTWAITTIMEOUT wout = { 0 };
		IMG_UINT64 t0 = OSClockus64();
		e = bridge(f, PVRSRV_BRIDGE_SRVCORE, PVRSRV_BRIDGE_SRVCORE_EVENTOBJECTWAITTIMEOUT, &win, sizeof(win),
		    &wout, sizeof(wout));
		IMG_UINT64 dt = OSClockus64() - t0;
		CHECK(e == 0 && wout.eError == PVRSRV_ERROR_TIMEOUT && dt >= 15000,
		    "EVENTOBJECTWAITTIMEOUT 20 ms -> %d/%s after %llu us", e, PVRSRVGetErrorString(wout.eError),
		    (unsigned long long)dt);
		PVRSRV_BRIDGE_IN_EVENTOBJECTCLOSE cin = { .hOSEventKM = oout.hOSEvent };
		PVRSRV_BRIDGE_OUT_EVENTOBJECTCLOSE cout = { 0 };
		e = bridge(f, PVRSRV_BRIDGE_SRVCORE, PVRSRV_BRIDGE_SRVCORE_EVENTOBJECTCLOSE, &cin, sizeof(cin), &cout,
		    sizeof(cout));
		CHECK(e == 0 && cout.eError == PVRSRV_OK, "EVENTOBJECTCLOSE -> %d/%d", e, cout.eError);
	}
	if (!getenv("PVR_HOST_LMA")) {test_pmr_page_layout(f);test_guest_page_maps(f);}
	/* Exercise raw WC, cached, and the coherent request which this UMA device resolves to WC. */
	static const struct {
		PVRSRV_MEMALLOCFLAGS_T flags;
		enum pxk_cache expected;
	} cache_cases[] = {
		{ PVRSRV_MEMALLOCFLAG_UNCACHED_WC, PXK_CACHE_WC },
		{ PVRSRV_MEMALLOCFLAG_CACHE_INCOHERENT, PXK_CACHE_CACHED },
		{ PVRSRV_MEMALLOCFLAG_CACHE_COHERENT, PXK_CACHE_WC },
	};
	for (size_t i = 0; i < sizeof(cache_cases) / sizeof(cache_cases[0]); ++i) {
		PVRSRV_BRIDGE_IN_PHYSMEMNEWRAMBACKEDPMR in;
		PVRSRV_BRIDGE_OUT_PHYSMEMNEWRAMBACKEDPMR out;
		IMG_UINT32 map = 0;
		memset(&in, 0, sizeof(in));
		memset(&out, 0, sizeof(out));
		in.uiSize = 65536;
		in.uiChunkSize = 65536;
		in.ui32NumPhysChunks = 1;
		in.ui32NumVirtChunks = 1;
		in.pui32MappingTable = &map;
		in.ui32Log2PageSize = 12;
		in.uiFlags = cache_cases[i].flags | PVRSRV_MEMALLOCFLAG_CPU_READABLE | PVRSRV_MEMALLOCFLAG_CPU_WRITEABLE |
		    PVRSRV_MEMALLOCFLAG_GPU_READABLE | PVRSRV_MEMALLOCFLAG_GPU_WRITEABLE | PVRSRV_MEMALLOCFLAG_ZERO_ON_ALLOC;
		in.ui32AnnotationLength = 5;
		in.puiAnnotation = "test";
		in.ui32PID = 1;
		e = bridge(f, PVRSRV_BRIDGE_MM, PVRSRV_BRIDGE_MM_PHYSMEMNEWRAMBACKEDPMR, &in, sizeof(in), &out, sizeof(out));
		CHECK(e == 0 && out.eError == PVRSRV_OK, "MM/PHYSMEMNEWRAMBACKEDPMR 64 KiB -> %d/%s handle %p", e,
		    PVRSRVGetErrorString(out.eError), out.hPMRPtr);
		if (out.eError == PVRSRV_OK) {
			struct mapple_pvr_mmap m = { .fd = -1, .offset = (uint64_t)(uintptr_t)out.hPMRPtr << 14, .length = 65536,
			    .prot = 3, .flags = 1 };
			e = PVRXnuIoctl(f, MAPPLE_PVR_MMAP, &m);
			CHECK(e == 0 && m.addr != 0, "MAPPLE_PVR_MMAP (0x%lx) -> %d at %llx", (unsigned long)MAPPLE_PVR_MMAP,
			    e, (unsigned long long)m.addr);
			if (e == 0) {
				volatile IMG_UINT32 *p = (volatile IMG_UINT32 *)(uintptr_t)m.addr;
				if (!getenv("PVR_HOST_LMA")) {
					CHECK(pvr_host_mapping_has_cache((void *)(uintptr_t)m.addr, cache_cases[i].expected),
					    "UMA allocation and user map agree on effective cache mode %u", (unsigned)cache_cases[i].expected);
				}
				IMG_UINT32 z = p[0] | p[16383];
				p[0] = 0xc0ffee01;
				p[16383] = 0x600df00d;
				CHECK(z == 0 && p[0] == 0xc0ffee01 && p[16383] == 0x600df00d, "mapping zeroed and writable");
				struct mapple_pvr_munmap u = { .addr = m.addr, .length = 65536 };
				e = PVRXnuIoctl(f, MAPPLE_PVR_MUNMAP, &u);
				CHECK(e == 0, "MAPPLE_PVR_MUNMAP (0x%lx) -> %d", (unsigned long)MAPPLE_PVR_MUNMAP, e);
			}
			PVRSRV_BRIDGE_IN_PMRUNREFUNLOCKPMR uin = { .hPMR = out.hPMRPtr };
			PVRSRV_BRIDGE_OUT_PMRUNREFUNLOCKPMR uout = { 0 };
			e = bridge(f, PVRSRV_BRIDGE_MM, PVRSRV_BRIDGE_MM_PMRUNREFUNLOCKPMR, &uin, sizeof(uin), &uout,
			    sizeof(uout));
			CHECK(e == 0 && uout.eError == PVRSRV_OK, "MM/PMRUNREFUNLOCKPMR -> %d/%s", e,
			    PVRSRVGetErrorString(uout.eError));
		}
	}
	/* 9. /dev/pvr_sync: rename + force SW only (Linux and BSD encodings) */
	{
		void *s = NULL;
		struct pvr_xnu_sync_rename r = { "vk-timeline" };
		e = PVRXnuSyncOpen(&s);
		int e1 = PVRXnuSyncIoctl(s, PVR_XNU_SYNC_IOC_RENAME, &r);
		int e2 = PVRXnuSyncIoctl(s, PVR_XNU_SYNC_IOC_FORCE_SW_ONLY_LINUX, NULL);
		CHECK(e == 0 && e1 == 0 && e2 == 0, "pvr_sync open/RENAME (0x%lx)/FORCE_SW_ONLY -> %d %d %d",
		    (unsigned long)PVR_XNU_SYNC_IOC_RENAME, e, e1, e2);
		PVRXnuSyncClose(s);
	}

	PVRXnuClose(f);
	PVRXnuDriverDeinit();
	printf("%s\n", g_fail ? "SOME CHECKS FAILED" : "ALL CHECKS PASSED");
	return g_fail;
}
