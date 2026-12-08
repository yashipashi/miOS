// SPDX-License-Identifier: GPL-3.0-or-later
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>

@protocol MPVRComputePipeline <NSObject>
- (BOOL)dispatchWords:(uint32_t *_Nonnull)words count:(size_t)count;
@end

// Principal-class contract for an app that embeds MapplePVRRenderer.
@protocol MPVRRenderProvider <NSObject>
- (nullable instancetype)initWithDriverURL:(NSURL *_Nonnull)driver
                       physicalDeviceIndex:(uint32_t)index;
// rgba is 0xRRGGBBAA. The GPU's completed readback is copied to the supplied IOSurface.
- (nullable id<MPVRComputePipeline>)newComputePipelineWithLibrary:(NSData *_Nonnull)library
                                                         function:(NSString *_Nonnull)function;
- (BOOL)clearSurface:(IOSurfaceRef _Nonnull)surface rgba:(uint32_t)rgba;
@end
