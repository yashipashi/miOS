// SPDX-License-Identifier: GPL-3.0-or-later
#include "mpvr_surface.h"
#include <CoreVideo/CVPixelBuffer.h>
#include <string.h>

static bool copy_rows(void *context, const uint8_t *source, size_t source_stride)
{
    IOSurfaceRef surface = context;
    const size_t width = IOSurfaceGetWidth(surface);
    const size_t height = IOSurfaceGetHeight(surface);
    const size_t bytes = width * 4;
    const size_t destination_stride = IOSurfaceGetBytesPerRow(surface);
    const size_t size = IOSurfaceGetAllocSize(surface);
    if (source_stride < bytes || destination_stride < bytes || bytes > size ||
        height - 1 > (size - bytes) / destination_stride)
        return false;
    if (IOSurfaceLock(surface, 0, NULL) != KERN_SUCCESS)
        return false;
    uint8_t *destination = IOSurfaceGetBaseAddress(surface);
    if (destination) {
        for (size_t y = 0; y < height; ++y)
            memcpy(destination + y * destination_stride, source + y * source_stride, bytes);
    }
    const kern_return_t result = IOSurfaceUnlock(surface, 0, NULL);
    return destination != NULL && result == KERN_SUCCESS;
}

bool mpvr_clear_to_surface(const MPVRRenderer *renderer, IOSurfaceRef surface, uint32_t rgba)
{
    if (!renderer || !surface || IOSurfaceGetPixelFormat(surface) != kCVPixelFormatType_32BGRA ||
        IOSurfaceGetPlaneCount(surface) != 0 || IOSurfaceGetBytesPerElement(surface) != 4 ||
        IOSurfaceGetElementWidth(surface) != 1 || IOSurfaceGetElementHeight(surface) != 1)
        return false;
    const size_t width = IOSurfaceGetWidth(surface);
    const size_t height = IOSurfaceGetHeight(surface);
    if (!width || !height || width > UINT32_MAX || height > UINT32_MAX || width > SIZE_MAX / 4)
        return false;
    return mpvr_clear_readback(renderer, (uint32_t)width, (uint32_t)height, rgba,
                               surface, copy_rows);
}
