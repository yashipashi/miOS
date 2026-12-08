// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the phone's own CoreImage Metal renderer on the private device.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#import <CoreImage/CoreImage.h>
#import <CoreGraphics/CoreGraphics.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc != 1 && argc != 4) return 1;
        void *library = NULL;
        id<MTLDevice> device = nil;
        if(argc == 1) device = MTLCreateSystemDefaultDevice();
        else {
            library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
            if (!library) { fprintf(stderr, "%s\n", dlerror()); return 2; }
            id (*openDevice)(const char *, const char *, uint64_t, void (*)(const char *, const char *)) =
                dlsym(library, "native_bridge_metal_open");
            device = openDevice ? openDevice(argv[2], argv[3], 0, NULL) : nil;
        }
        if (!device) return 2;
        puts("Opening the phone's CoreImage Metal renderer"); fflush(stdout);
        CIContext *context = [CIContext contextWithMTLDevice:device options:@{
            kCIContextUseSoftwareRenderer: @NO,
            kCIContextWorkingColorSpace: [NSNull null],
            kCIContextOutputColorSpace: [NSNull null]
        }];
        if (!context) { fputs("CoreImage refused Metal device\n", stderr); return 3; }
        enum { Width = 64, Height = 32 };
        CGRect bounds = CGRectMake(0, 0, Width, Height);
        CIImage *blue = [[CIImage imageWithColor:[CIColor colorWithRed:0 green:0 blue:1]] imageByCroppingToRect:bounds];
        CIImage *red = [[CIImage imageWithColor:[CIColor colorWithRed:1 green:0 blue:0]]
            imageByCroppingToRect:CGRectMake(0, 0, 32, Height)];
        CIImage *green = [[CIImage imageWithColor:[CIColor colorWithRed:0 green:1 blue:0 alpha:0.5]]
            imageByCroppingToRect:CGRectMake(48, 0, 16, Height)];
        CIImage *image = [green imageByCompositingOverImage:[red imageByCompositingOverImage:blue]];
        NSDictionary *properties = @{
            (__bridge NSString *)kIOSurfaceWidth: @(Width), (__bridge NSString *)kIOSurfaceHeight: @(Height),
            (__bridge NSString *)kIOSurfaceBytesPerElement: @4,
            (__bridge NSString *)kIOSurfacePixelFormat: @(UINT32_C(0x42475241))
        };
        IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)properties);
        if (!surface) return 3;
        MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
            width:Width height:Height mipmapped:NO];
        descriptor.storageMode = MTLStorageModeShared;
        descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        id<MTLTexture> texture = [device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
        id<MTLCommandQueue> queue = [device newCommandQueue];
        id<MTLCommandBuffer> command = [queue commandBuffer];
        if (!texture || !command) return 3;
        puts("Rendering CoreImage stripes to the shared IOSurface"); fflush(stdout);
        CGColorSpaceRef colorSpace = CGColorSpaceCreateWithName(kCGColorSpaceLinearSRGB);
        [context render:image toMTLTexture:texture commandBuffer:command bounds:bounds colorSpace:colorSpace];
        CGColorSpaceRelease(colorSpace);
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [command addCompletedHandler:^(id<MTLCommandBuffer> cb) { (void)cb; dispatch_semaphore_signal(done); }];
        [command commit];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC))) return 4;
        if (command.status != MTLCommandBufferStatusCompleted) {
            fprintf(stderr, "CoreImage Metal command: %s\n", command.error.localizedDescription.UTF8String); return 4;
        }
        if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL)) return 4;
        const uint8_t *bytes = IOSurfaceGetBaseAddress(surface);
        size_t row = IOSurfaceGetBytesPerRow(surface);
        unsigned bad = 0;
        for (unsigned x = 8; x < Width; x += 24) {
            const uint8_t *pixel = bytes + x * 4;
            printf("CoreImage pixel x=%u: %u,%u,%u,%u\n", x, pixel[0], pixel[1], pixel[2], pixel[3]);
        }
        for (unsigned y = 0; y < Height; ++y) for (unsigned x = 0; x < Width; ++x) {
            const uint8_t expected[4] = {x < 32 ? 0 : (x < 48 ? 255 : 128), x >= 48 ? 128 : 0, x < 32 ? 255 : 0, 255};
            const uint8_t *pixel = bytes + y * row + x * 4;
            for (unsigned c = 0; c < 4; ++c) if (abs((int)pixel[c] - expected[c]) > 1) { ++bad; break; }
        }
        IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
        char status[2048] = {0};
        size_t (*report)(char *, size_t) = library ? dlsym(library, "native_bridge_metal_status") : NULL;
        if (report) report(status, sizeof status);
        printf("CoreImage pixels: %u/%u matched; Metal %s\n", Width * Height - bad, Width * Height, status);
        CFRelease(surface);
        return bad ? 5 : 0;
    }
}
