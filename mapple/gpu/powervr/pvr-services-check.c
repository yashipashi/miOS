// SPDX-License-Identifier: MIT
// Direct BSD Services client for the Volcanic DDK, without a Vulkan or Android loader.
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "pvr_xnu_uapi.h"
#include "pvr_bridge.h"
#include "common_srvcore_bridge.h"
#include "common_mm_bridge.h"
#include "pvrversion.h"
#include "services_km.h"

static int bridge(int fd, uint32_t group, uint32_t function, void *input, size_t inlen, void *output, size_t outlen)
{
    const struct pvr_xnu_srvkm_cmd request = {
        .bridge_id = group, .bridge_func_id = function,
        .in_data_ptr = (uintptr_t)input, .out_data_ptr = (uintptr_t)output,
        .in_data_size = (uint32_t)inlen, .out_data_size = (uint32_t)outlen,
    };
    if (ioctl(fd, PVR_XNU_DRM_IOCTL_SRVKM_CMD, &request) < 0) {
        perror("Services ioctl");
        return -1;
    }
    return 0;
}

static int query(int fd)
{
    char name[16] = {0};
    struct pvr_xnu_drm_version version = { .name_len = sizeof(name) - 1, .name = (uintptr_t)name };
    if (ioctl(fd, PVR_XNU_DRM_IOCTL_VERSION, &version) < 0) { perror("DRM version"); return 1; }
    printf("Kernel services: %s %d.%d@%d\n", name, version.version_major, version.version_minor,
           version.version_patchlevel);
    if (strcmp(name, "pvr") || version.version_major != PVRVERSION_MAJ ||
        version.version_minor != PVRVERSION_MIN || version.version_patchlevel != PVRVERSION_BUILD) return 2;

    /* The factory 64-bit RGX services client build options, from the normal CONNECT handshake. */
    PVRSRV_BRIDGE_IN_CONNECT input = { .ui32ClientBuildOptions = UINT32_C(0x80000010),
        .ui32ClientDDKBuild = PVRVERSION_BUILD, .ui32ClientDDKVersion = PVRVERSION_PACK(PVRVERSION_MAJ, PVRVERSION_MIN),
        .ui32Flags = SRV_FLAGS_CLIENT_64BIT_COMPAT };
    PVRSRV_BRIDGE_OUT_CONNECT output = {0};
    if (bridge(fd, PVRSRV_BRIDGE_SRVCORE, PVRSRV_BRIDGE_SRVCORE_CONNECT,
               &input, sizeof(input), &output, sizeof(output))) return 3;
    if (output.eError != PVRSRV_OK) { fprintf(stderr, "CONNECT: %d\n", output.eError); return 3; }
    const uint64_t id = output.ui64PackedBvnc;
    printf("Services GPU: %u.%u.%u.%u\n", (unsigned)(id >> 48), (unsigned)(id >> 32) & 65535,
           (unsigned)(id >> 16) & 65535, (unsigned)id & 65535);
    if (id != UINT64_C(0x0023000301980065)) return 4;

    /* This no-input call has a C placeholder, but its registered wire size is zero. */
    PVRSRV_BRIDGE_OUT_HEAPCFGHEAPCONFIGCOUNT count = {0};
    if (bridge(fd, PVRSRV_BRIDGE_MM, PVRSRV_BRIDGE_MM_HEAPCFGHEAPCONFIGCOUNT,
               NULL, 0, &count, sizeof(count))) return 5;
    if (count.eError || !count.ui32NumHeapConfigs) { fprintf(stderr, "Heap configurations: %d (%u)\n",
                                                              count.eError, count.ui32NumHeapConfigs); return 5; }
    PVRSRV_BRIDGE_IN_HEAPCFGHEAPCOUNT heaps = { .ui32HeapConfigIndex = 0 };
    PVRSRV_BRIDGE_OUT_HEAPCFGHEAPCOUNT heap_count = {0};
    if (bridge(fd, PVRSRV_BRIDGE_MM, PVRSRV_BRIDGE_MM_HEAPCFGHEAPCOUNT,
               &heaps, sizeof(heaps), &heap_count, sizeof(heap_count))) return 6;
    if (heap_count.eError || !heap_count.ui32NumHeaps) { fprintf(stderr, "Client heaps: %d (%u)\n",
        heap_count.eError, heap_count.ui32NumHeaps); return 6; }
    printf("Memory service: %u heap configurations, %u heaps in configuration 0\n",
           count.ui32NumHeapConfigs, heap_count.ui32NumHeaps);
    return 0;
}

int main(void)
{
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open render node"); return 1; }
    int result = query(fd);
    if (close(fd) < 0 && !result) { perror("close render node"); return 1; }
    return result;
}
