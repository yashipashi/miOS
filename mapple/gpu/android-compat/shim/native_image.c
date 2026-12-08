// SPDX-License-Identifier: GPL-3.0-or-later
// Authentic gralloc handles over retained native surface memory. No handle fields
// are synthesized: the configured Android HAL makes and releases every handle.
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <android/hardware_buffer.h>
#include <hardware/gralloc1.h>
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "acompat.h"
#include "native_image.h"
#include "pvr_xnu_uapi.h"

extern void *android_dlopen(const char *, int);
extern void *android_dlsym(void *, const char *);
extern int bionic___system_property_get(const char *, char *);

_Static_assert(sizeof(struct acompat_image_desc) == sizeof(AHardwareBuffer_Desc), "native image descriptor ABI");
_Static_assert(sizeof(AHardwareBuffer_Desc) == 40, "Android AHardwareBuffer descriptor ABI");
struct AHardwareBuffer {
    uint64_t magic;
    atomic_uint references;
    AHardwareBuffer_Desc description;
    buffer_handle_t handle;
};
#define IMAGE_MAGIC UINT64_C(0x4d41505041484231)
static pthread_once_t provider_once = PTHREAD_ONCE_INIT;
static hw_module_t *provider_module;
static gralloc1_device_t *provider_device;
static int provider_error = -19;
static atomic_ullong images_live, images_created, images_released, release_failures;
static _Thread_local int initializing;
static _Thread_local struct {
    int active, fd, used;
    size_t primary_bytes;
} supplied;

static void initialize_provider(void)
{
    initializing = 1;
    const char *path = getenv("ACOMPAT_GRALLOC_HAL");
    if (!path || !*path) goto done;
    char host[PATH_MAX];
    void *library = android_dlopen(vfs_translate(path, host, sizeof host), 2);
    if (!library) goto done;
    hw_module_t *module = android_dlsym(library, "HMI");
    if (!module || module->tag != HARDWARE_MODULE_TAG || !module->id ||
        strcmp(module->id, GRALLOC_HARDWARE_MODULE_ID) || (module->module_api_version >> 8) != 1 || !module->methods || !module->methods->open)
        goto done;
    provider_module = module;
    gralloc1_device_t *device = NULL;
    if (gralloc1_open(module, &device) || !device || !device->getFunction) goto done;
    const int required[] = { GRALLOC1_FUNCTION_CREATE_DESCRIPTOR, GRALLOC1_FUNCTION_DESTROY_DESCRIPTOR,
        GRALLOC1_FUNCTION_SET_DIMENSIONS, GRALLOC1_FUNCTION_SET_FORMAT,
        GRALLOC1_FUNCTION_SET_CONSUMER_USAGE, GRALLOC1_FUNCTION_SET_PRODUCER_USAGE,
        GRALLOC1_FUNCTION_ALLOCATE, GRALLOC1_FUNCTION_RELEASE, GRALLOC1_FUNCTION_GET_STRIDE };
    for (size_t i = 0; i < sizeof required / sizeof *required; ++i) {
        if (!device->getFunction(device, required[i])) { gralloc1_close(device); goto done; }
    }
    provider_device = device;
    provider_error = 0;
done:
    initializing = 0;
}
static int provider_ready(void)
{
    if (initializing) return provider_device ? 0 : -19;
    pthread_once(&provider_once, initialize_provider);
    return provider_error;
}
int bionic_hw_get_module(const char *id, const hw_module_t **out)
{
    if (out) *out = NULL;
    if (!id || !out || strcmp(id, GRALLOC_HARDWARE_MODULE_ID)) return -2;
    if (initializing) { *out = provider_module; return provider_module ? 0 : -19; }
    int error = provider_ready();
    if (!error) *out = provider_module;
    return error;
}
int bionic_property_get(const char *key, char *value, const char *fallback)
{
    if (!key || !value) return 0;
    int n = bionic___system_property_get(key, value);
    if (n > 0) return n;
    if (!fallback) { value[0] = 0; return 0; }
    size_t length = strlcpy(value, fallback, 92);
    return (int)(length < 92 ? length : 91);
}
int32_t bionic_property_get_int32(const char *key, int32_t fallback)
{
    char value[92], *end;
    if (!key || bionic___system_property_get(key, value) <= 0) return fallback;
    errno = 0;
    long parsed = strtol(value, &end, 0);
    if (errno || end == value || *end || parsed < INT32_MIN || parsed > INT32_MAX) return fallback;
    return (int32_t)parsed;
}
size_t bionic___strlcpy_chk(char *to, const char *from, size_t length, size_t capacity)
{
    if (length > capacity) abort();
    return strlcpy(to, from, length);
}
bool bionic_no_ion(void) { return false; }
int bionic_native_unavailable(void) { return -19; }
int bionic_ion_import(int allocator, int fd, int *handle)
{
    (void)allocator;
    if (!handle) return -22;
    int copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0) return -xlat_errno_d2l(errno);
    *handle = copy;
    return 0;
}
int bionic_ion_free(int allocator, int handle)
{
    (void)allocator;
    return close(handle) ? -xlat_errno_d2l(errno) : 0;
}
int bionic_ion_close(int fd) { return close(fd) ? -xlat_errno_d2l(errno) : 0; }
int bionic_ion_unsupported(void) { return -38; }
void *bionic_CreateDmabufHeapBufferAllocator(void) { return calloc(1, 1); }
void bionic_FreeDmabufHeapBufferAllocator(void *allocator) { free(allocator); }
static void number(CFMutableDictionaryRef d, CFStringRef key, uint64_t value)
{
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberSInt64Type, &value);
    if (n) { CFDictionarySetValue(d, key, n); CFRelease(n); }
}
int bionic_DmabufHeapAlloc(void *allocator, const char *heap, size_t length, unsigned legacy_flags, size_t alignment)
{
    (void)legacy_flags; // Android's dma-heap path ignores the legacy ION flags.
    size_t page = vm_page_size;
    if (!allocator || !heap || !length || !page || (page & (page - 1)) ||
        length > INT64_MAX || length > SIZE_MAX - (page - 1) || alignment > page) return -22;
    // These are cached heaps. An uncached request cannot be met by cached pages.
    if (strcmp(heap, "system") && strcmp(heap, "mtk_mm")) return -95;
    if (supplied.active && !supplied.used && length == supplied.primary_bytes) {
        int copy = fcntl(supplied.fd, F_DUPFD_CLOEXEC, 0);
        if (copy < 0) return -xlat_errno_d2l(errno);
        supplied.used = 1;
        return copy;
    }
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!d) return -12;
    number(d, kIOSurfaceWidth, 1); number(d, kIOSurfaceHeight, 1);
    number(d, kIOSurfaceBytesPerElement, 1); number(d, kIOSurfaceBytesPerRow, 1);
    number(d, kIOSurfaceAllocSize, (length + page - 1) & ~(page - 1));
    IOSurfaceRef surface = IOSurfaceCreate(d); CFRelease(d);
    if (!surface) return -12;
    int render = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    struct mapple_pvr_iosurface_fd exported = { .surface_id = IOSurfaceGetID(surface), .fd = -1 };
    int result = render < 0 ? -1 : ioctl(render, MAPPLE_PVR_IOSURFACE_FD, &exported);
    if (render >= 0) close(render);
    CFRelease(surface);
    return result ? -12 : exported.fd;
}
#define GF(N) ((GRALLOC1_PFN_##N)provider_device->getFunction(provider_device, GRALLOC1_FUNCTION_##N))
static int gralloc_error(int error)
{
    if (!error) return 0;
    if (error == GRALLOC1_ERROR_NO_RESOURCES) return -12;
    if (error == GRALLOC1_ERROR_UNSUPPORTED) return -95;
    return -22;
}
int bionic_AHardwareBuffer_allocate(const void *raw, void **out)
{
    if (out) *out = NULL;
    if (!raw || !out) return -22;
    const AHardwareBuffer_Desc *d = raw;
    const uint64_t known = AHARDWAREBUFFER_USAGE_CPU_READ_MASK | AHARDWAREBUFFER_USAGE_CPU_WRITE_MASK |
        AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
        AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER;
    const uint64_t read = d->usage & AHARDWAREBUFFER_USAGE_CPU_READ_MASK;
    const uint64_t write = d->usage & AHARDWAREBUFFER_USAGE_CPU_WRITE_MASK;
    if (!d->width || !d->height || d->layers != 1 || d->rfu0 || d->rfu1 ||
        (d->format != 1 && d->format != 5) || (d->usage & ~known) ||
        (read && read != AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN) ||
        (write && write != AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN)) return -95;
    int error = provider_ready(); if (error) return error;
    gralloc1_buffer_descriptor_t descriptor = 0; buffer_handle_t handle = NULL;
    error = GF(CREATE_DESCRIPTOR)(provider_device, &descriptor);
    if (error) return gralloc_error(error);
    const uint64_t cpu_read = read ? GRALLOC1_CONSUMER_USAGE_CPU_READ_OFTEN : 0;
    const uint64_t producer = cpu_read | (write ? GRALLOC1_PRODUCER_USAGE_CPU_WRITE_OFTEN : 0) |
        ((d->usage & AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT) ? GRALLOC1_PRODUCER_USAGE_GPU_RENDER_TARGET : 0);
    const uint64_t consumer = cpu_read |
        ((d->usage & AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER) ? GRALLOC1_CONSUMER_USAGE_GPU_DATA_BUFFER : 0) |
        ((d->usage & AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE) ? GRALLOC1_CONSUMER_USAGE_GPU_TEXTURE : 0);
    if (!(error = GF(SET_DIMENSIONS)(provider_device, descriptor, d->width, d->height)) &&
        !(error = GF(SET_FORMAT)(provider_device, descriptor, (int32_t)d->format)) &&
        !(error = GF(SET_CONSUMER_USAGE)(provider_device, descriptor, consumer)) &&
        !(error = GF(SET_PRODUCER_USAGE)(provider_device, descriptor, producer)))
        error = GF(ALLOCATE)(provider_device, 1, &descriptor, &handle);
    GF(DESTROY_DESCRIPTOR)(provider_device, descriptor);
    if (error) return gralloc_error(error);
    if (!handle) return -12;
    struct AHardwareBuffer *image = calloc(1, sizeof *image);
    if (!image) { GF(RELEASE)(provider_device, handle); return -12; }
    image->magic = IMAGE_MAGIC; atomic_init(&image->references, 1);
    image->description = *d; image->handle = handle;
    error = GF(GET_STRIDE)(provider_device, handle, &image->description.stride);
    if (error) { GF(RELEASE)(provider_device, handle); free(image); return gralloc_error(error); }
    *out = image;
    atomic_fetch_add(&images_created, 1); atomic_fetch_add(&images_live, 1);
    return 0;
}
void bionic_AHardwareBuffer_acquire(void *raw)
{
    struct AHardwareBuffer *image = raw;
    if (!image) return;
    assert(image->magic == IMAGE_MAGIC); atomic_fetch_add(&image->references, 1);
}
void bionic_AHardwareBuffer_release(void *raw)
{
    struct AHardwareBuffer *image = raw;
    if (!image) return;
    assert(image->magic == IMAGE_MAGIC);
    if (atomic_fetch_sub(&image->references, 1) != 1) return;
    if (GF(RELEASE)(provider_device, image->handle)) atomic_fetch_add(&release_failures, 1);
    atomic_fetch_sub(&images_live, 1); atomic_fetch_add(&images_released, 1);
    image->magic = 0; free(image);
}
void bionic_AHardwareBuffer_describe(const void *raw, void *out)
{
    const struct AHardwareBuffer *image = raw;
    assert(image && image->magic == IMAGE_MAGIC && out);
    memcpy(out, &image->description, sizeof image->description);
}
const void *bionic_AHardwareBuffer_getNativeHandle(const void *raw)
{
    const struct AHardwareBuffer *image = raw;
    assert(image && image->magic == IMAGE_MAGIC); return image->handle;
}
int bionic_AHardwareBuffer_createFromHandle(const void *d, const void *h, int method, void **out)
{
    (void)d; (void)h; (void)method;
    if (out) *out = NULL;
    return -95;
}
int acompat_native_image_from_fd(int fd, uint64_t bytes, uint32_t stride,
                                const struct acompat_image_desc *d, void **out)
{
    if (out) *out = NULL;
    if (!d || !out || fd < 0 || !stride || stride < d->width || supplied.active) return -22;
    uint64_t primary = (uint64_t)stride * d->height * 4;
    if (!primary || primary > SIZE_MAX || primary > bytes || primary / 4 / stride != d->height) return -22;
    int error = provider_ready(); if (error) return error;
    supplied.active = 1; supplied.fd = fd; supplied.used = 0; supplied.primary_bytes = (size_t)primary;
    error = bionic_AHardwareBuffer_allocate(d, out);
    int used = supplied.used; supplied.active = 0; supplied.fd = -1; supplied.primary_bytes = 0;
    if (error) return error;
    struct AHardwareBuffer *image = *out;
    if (!used || image->description.stride != stride) {
        bionic_AHardwareBuffer_release(image); *out = NULL; return -95;
    }
    return 0;
}
void acompat_native_image_counts(uint64_t out[4])
{
    if (!out) return;
    out[0] = atomic_load(&images_live); out[1] = atomic_load(&images_created);
    out[2] = atomic_load(&images_released); out[3] = atomic_load(&release_failures);
}

