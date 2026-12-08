// SPDX-License-Identifier: GPL-3.0-or-later
#import "MPVRRenderProvider.h"
#import "mpvr_surface.h"
#include <string.h>

@interface MapplePVRComputePipeline : NSObject <MPVRComputePipeline>
- (instancetype)initWithRenderer:(MPVRRenderer *)renderer library:(NSData *)library function:(NSString *)name;
@end

@implementation MapplePVRComputePipeline {
    MPVRCompute *_compute;
}
- (instancetype)initWithRenderer:(MPVRRenderer *)renderer library:(NSData *)library function:(NSString *)name
{
    self = [super init];
    if (!self)
        return nil;
    const char *entry = name.UTF8String;
    if (!entry || strlen(entry) != [name lengthOfBytesUsingEncoding:NSUTF8StringEncoding])
        return nil;
    _compute = mpvr_compute_open(renderer, library.bytes, library.length, entry);
    return _compute ? self : nil;
}
- (void)dealloc
{
    mpvr_compute_close(_compute);
}
- (BOOL)dispatchWords:(uint32_t *)words count:(size_t)count
{
    return mpvr_compute_words(_compute, words, count);
}
@end

@interface MapplePVRRenderProvider : NSObject <MPVRRenderProvider>
@end

@implementation MapplePVRRenderProvider {
    MPVRRenderer *_renderer;
}

- (instancetype)initWithDriverURL:(NSURL *)driver physicalDeviceIndex:(uint32_t)index
{
    self = [super init];
    if (!self || !driver.isFileURL)
        return nil;
    _renderer = mpvr_renderer_open(driver.fileSystemRepresentation, index);
    return _renderer ? self : nil;
}

- (void)dealloc
{
    mpvr_renderer_close(_renderer);
}

- (id<MPVRComputePipeline>)newComputePipelineWithLibrary:(NSData *)library function:(NSString *)function
{
    return [[MapplePVRComputePipeline alloc] initWithRenderer:_renderer library:library function:function];
}

- (BOOL)clearSurface:(IOSurfaceRef)surface rgba:(uint32_t)rgba
{
    return mpvr_clear_to_surface(_renderer, surface, rgba);
}
@end
