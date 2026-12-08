// SPDX-License-Identifier: GPL-3.0-or-later
#import "MPVRRenderProvider.h"
#import <Foundation/Foundation.h>
#import <CoreVideo/CVPixelBuffer.h>
#include <stdio.h>
#include <string.h>

enum { Width = 61, Height = 32, Pitch = 320, Padding = 0xa5 };

static IOSurfaceRef create_surface(OSType format)
{
    NSDictionary *properties = @{
        (__bridge NSString *)kIOSurfaceWidth: @(Width),
        (__bridge NSString *)kIOSurfaceHeight: @(Height),
        (__bridge NSString *)kIOSurfaceBytesPerElement: @4,
        (__bridge NSString *)kIOSurfaceBytesPerRow: @(Pitch),
        (__bridge NSString *)kIOSurfacePixelFormat: @(format)
    };
    return IOSurfaceCreate((__bridge CFDictionaryRef)properties);
}

static bool check(IOSurfaceRef surface, const uint8_t bgra[4])
{
    if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) != KERN_SUCCESS)
        return false;
    const uint8_t *rows = IOSurfaceGetBaseAddress(surface);
    const size_t stride = IOSurfaceGetBytesPerRow(surface);
    bool valid = rows && stride >= Width * 4;
    for (size_t y = 0; y < Height && valid; ++y) {
        const uint8_t *row = rows + y * stride;
        for (size_t x = 0; x < Width && valid; ++x)
            valid = memcmp(row + x * 4, bgra, 4) == 0;
        for (size_t i = Width * 4; i < stride && valid; ++i)
            valid = row[i] == Padding;
    }
    const kern_return_t result = IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
    return valid && result == KERN_SUCCESS;
}

static bool render(id<MPVRRenderProvider> renderer, IOSurfaceRef surface)
{
    if (IOSurfaceLock(surface, 0, NULL) != KERN_SUCCESS)
        return false;
    uint8_t *base = IOSurfaceGetBaseAddress(surface);
    if (base)
        memset(base, Padding, IOSurfaceGetBytesPerRow(surface) * Height);
    const kern_return_t result = IOSurfaceUnlock(surface, 0, NULL);
    if (!base || result != KERN_SUCCESS)
        return false;
    const uint32_t colors[] = {0x0000ffff, 0xffff00ff};
    const uint8_t pixels[][4] = {{255, 0, 0, 255}, {0, 255, 255, 255}};
    for (unsigned i = 0; i < 2; ++i) {
        if (![renderer clearSurface:surface rgba:colors[i]]) {
            fprintf(stderr, "surface submission failed, format 0x%08x, planes %zu, stride %zu\n",
                    IOSurfaceGetPixelFormat(surface), IOSurfaceGetPlaneCount(surface),
                    IOSurfaceGetBytesPerRow(surface));
            return false;
        }
        if (!check(surface, pixels[i])) {
            fprintf(stderr, "pixel or padding mismatch on pass %u\n", i);
            return false;
        }
        printf("GPU readback to IOSurface %08x: %u pixels and row padding verified\n",
               colors[i], Width * Height);
    }
    return true;
}

static bool check_compute(id<MPVRRenderProvider> renderer, const char *path)
{
    NSData *library = [NSData dataWithContentsOfFile:@(path)];
    if (!library)
        return false;
    if ([renderer newComputePipelineWithLibrary:library function:@"two_buffers"]) {
        fprintf(stderr, "one-buffer interface accepted a two-buffer kernel\n");
        return false;
    }
    id<MPVRComputePipeline> pipeline = [renderer newComputePipelineWithLibrary:library
                                                                       function:@"update_words"];
    if (!pipeline)
        return false;
    // The prime length exercises a partially filled final group.
    enum { Count = 257 };
    uint32_t words[Count], expected[Count];
    for (unsigned i = 0; i < Count; ++i)
        words[i] = expected[i] = 0x7fffffffu ^ (i * 13);
    for (unsigned round = 0; round < 2; ++round) {
        for (unsigned i = 0; i < Count; ++i)
            expected[i] = (expected[i] * 5u) ^ (i + 17u);
        if (![pipeline dispatchWords:words count:Count] || memcmp(words, expected, sizeof words))
            return false;
    }
    printf("compiled Metal kernel: %u words verified in two dispatches\n", Count);
    return true;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc != 3 && argc != 4) {
            fprintf(stderr, "usage: surface-check BUNDLE DRIVER [WORD_CHECK_METALLIB]\n");
            return 2;
        }
        NSURL *bundleURL = [NSURL fileURLWithPath:@(argv[1]) isDirectory:YES];
        NSBundle *bundle = [NSBundle bundleWithURL:bundleURL];
        NSError *error = nil;
        if (![bundle loadAndReturnError:&error]) {
            fprintf(stderr, "renderer bundle load failed: %s\n", error.localizedDescription.UTF8String ?: argv[1]);
            return 1;
        }
        Class factory = bundle.principalClass;
        if (![factory instancesRespondToSelector:@selector(initWithDriverURL:physicalDeviceIndex:)]) {
            fprintf(stderr, "renderer bundle has no compatible principal class\n");
            return 1;
        }
        id<MPVRRenderProvider> renderer = [[factory alloc]
            initWithDriverURL:[NSURL fileURLWithPath:@(argv[2])] physicalDeviceIndex:0];
        if (!renderer)
            return 1;
        IOSurfaceRef surface = create_surface(kCVPixelFormatType_32BGRA);
        IOSurfaceRef argb = create_surface(kCVPixelFormatType_32ARGB);
        bool ok = false;
        if (!surface || !argb)
            fprintf(stderr, "IOSurface creation failed\n");
        else if ([renderer clearSurface:argb rgba:0])
            fprintf(stderr, "incompatible pixel format accepted\n");
        else
            ok = render(renderer, surface);
        if (ok && argc == 4) {
            ok = check_compute(renderer, argv[3]);
            if (!ok) fprintf(stderr, "compiled Metal kernel check failed\n");
        }
        if (surface) CFRelease(surface);
        if (argb) CFRelease(argb);
        return ok ? 0 : 1;
    }
}
