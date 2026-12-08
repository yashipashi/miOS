/* Enable the vendor's ordinary MAIN/HWR trace around a GPU workload. Run
 * inside the same authenticated userspace environment as the Vulkan probe.
 * The existing DDK recovery report prints the firmware's trace ring. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 4 || (strcmp(argv[3], "on") && strcmp(argv[3], "power") &&
                     strcmp(argv[3], "off") && strcmp(argv[3], "dump"))) {
        fprintf(stderr, "usage: %s <android-compat dylib> <vendor libsrv_um.so> on|power|off|dump\n", argv[0]);
        return 2;
    }
    void *compat = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!compat) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    void (*hooks)(void) = dlsym(compat, "acompat_install_hooks");
    void *(*vendor_open)(const char *, int) = dlsym(compat, "android_dlopen");
    void *(*vendor_sym)(void *, const char *) = dlsym(compat, "android_dlsym");
    const char *(*vendor_error)(void) = dlsym(compat, "android_dlerror");
    if (!hooks || !vendor_open || !vendor_sym || !vendor_error) {
        fprintf(stderr, "Missing Android loader entry point\n");
        return 1;
    }
    hooks();
    void *services = vendor_open(argv[2], 2); /* Android RTLD_NOW */
    if (!services) { fprintf(stderr, "Opening vendor services: %s\n", vendor_error()); return 1; }
    int (*connect)(void **, uint32_t) = vendor_sym(services, "PVRSRVConnect");
    int (*set_log)(void *, uint32_t) = vendor_sym(services, "RGXFWDebugSetFWLog");
    void (*dump)(void *, uint32_t) = vendor_sym(services, "PVRSRVDumpDebugInfo");
    void (*disconnect)(void *) = vendor_sym(services, "PVRSRVDisconnect");
    if (!connect || !set_log || !dump || !disconnect) {
        fprintf(stderr, "Vendor services lacks the firmware log API\n");
        return 1;
    }
    void *connection = NULL;
    int error = connect(&connection, 0);
    if (error || !connection) {
        fprintf(stderr, "PVRSRVConnect returned %d\n", error);
        return 1;
    }
    if (!strcmp(argv[3], "dump")) {
        dump(connection, 1); /* DEBUG_REQUEST_VERBOSITY_MEDIUM includes FW trace. */
        puts("Requested the driver's current firmware log via PVRSRVDumpDebugInfo");
        disconnect(connection);
        return 0;
    }
    /* rgx_fwif_km.h: TRACE=1, MAIN=2, PM=0x40, POW=0x200, HWR=0x400.
     * The optional power mask is the vendor MTK_FW_DEBUG_LOG grouping. */
    uint32_t mask = 0;
    if (!strcmp(argv[3], "on")) mask = 0x403;
    if (!strcmp(argv[3], "power")) mask = 0x643;
    /* This OEM wrapper returns IMG_BOOL. PVRSRVConnect returns PVRSRV_ERROR. */
    int accepted = set_log(connection, mask);
    printf("Stock RGXFWDebugSetFWLog(mask=0x%x) %s (returned %d)\n",
           mask, accepted ? "accepted" : "failed", accepted);
    disconnect(connection);
    return !accepted;
}
