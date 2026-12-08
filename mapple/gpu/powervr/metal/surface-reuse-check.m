// SPDX-License-Identifier: MIT
// Authored IOSurface aliasing, CPU publication and cached-storage lifetime checks.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#define REQUIRE(x) do { if(!(x)){fprintf(stderr,"surface reuse check failed at %d: %s\n",__LINE__,#x);return 1;} } while(0)
enum { Width=64, Height=32, Row=Width*4 };

static IOSurfaceRef makeSurface(void) {
    NSDictionary *properties=@{(__bridge NSString*)kIOSurfaceWidth:@(Width),
        (__bridge NSString*)kIOSurfaceHeight:@(Height),
        (__bridge NSString*)kIOSurfaceBytesPerElement:@4,
        (__bridge NSString*)kIOSurfaceBytesPerRow:@(Row),
        (__bridge NSString*)kIOSurfacePixelFormat:@(0x52474241)};
    return IOSurfaceCreate((__bridge CFDictionaryRef)properties);
}
static BOOL finish(id<MTLCommandBuffer> command) {
    dispatch_semaphore_t done=dispatch_semaphore_create(0);
    [command addCompletedHandler:^(id<MTLCommandBuffer> result){(void)result;dispatch_semaphore_signal(done);}];
    [command commit];
    if(dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,8*NSEC_PER_SEC)))return NO;
    if(command.status!=MTLCommandBufferStatusCompleted){fprintf(stderr,"surface command: %s\n",command.error.description.UTF8String);return NO;}
    return YES;
}
static BOOL readPixels(id<MTLDevice> device,id<MTLCommandQueue> queue,id<MTLTexture> texture,
                       id<MTLTexture> clearTarget,unsigned color) {
    id<MTLBuffer> result=[device newBufferWithLength:Row*Height options:MTLResourceStorageModeShared];
    if(!result)return NO;
    id<MTLCommandBuffer> command=[queue commandBuffer];
    if(clearTarget){
        MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=clearTarget;
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(color==0,color==1,color==2,1);
        id<MTLRenderCommandEncoder> render=[command renderCommandEncoderWithDescriptor:pass];
        if(!render)return NO;
        [render endEncoding];
    }
    id<MTLBlitCommandEncoder> blit=[command blitCommandEncoder];
    if(!blit)return NO;
    [blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
        sourceSize:MTLSizeMake(Width,Height,1) toBuffer:result destinationOffset:0
        destinationBytesPerRow:Row destinationBytesPerImage:Row*Height];
    [blit endEncoding];if(!finish(command))return NO;
    const uint8_t *bytes=result.contents;
    for(unsigned i=0;i<Width*Height;i++)for(unsigned c=0;c<4;c++)
        if(bytes[i*4+c]!=(c==color||c==3?255:0))return NO;
    return YES;
}
static BOOL readResourceIDs(id<MTLDevice> device,id<MTLCommandQueue> queue,id<MTLTexture> texture,const char *path) {
    if(@available(macOS 13.0,iOS 16.0,*)){
        NSError *error=nil;
        id<MTLLibrary> library=[device newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&error];
        id<MTLFunction> function=[library newFunctionWithName:@"resource_ids"];
        id<MTLComputePipelineState> pipeline=function?[device newComputePipelineStateWithFunction:function error:&error]:nil;
        if(!pipeline){fprintf(stderr,"resource ID pipeline: %s\n",error.description.UTF8String);return NO;}
        MTLSamplerDescriptor *sd=[MTLSamplerDescriptor new];sd.supportArgumentBuffers=YES;
        id<MTLSamplerState> sampler=[device newSamplerStateWithDescriptor:sd];
        id<MTLBuffer> arguments=[device newBufferWithLength:16 options:MTLResourceStorageModeShared];
        id<MTLBuffer> output=[device newBufferWithLength:Width*Height*16 options:MTLResourceStorageModeShared];
        if(!sampler||!arguments||!output)return NO;
        uint64_t *ids=arguments.contents;ids[0]=texture.gpuResourceID._impl;ids[1]=sampler.gpuResourceID._impl;
        id<MTLCommandBuffer> command=[queue commandBuffer];
        id<MTLComputeCommandEncoder> compute=[command computeCommandEncoder];
        [compute setComputePipelineState:pipeline];[compute setBuffer:arguments offset:0 atIndex:0];
        [compute setBuffer:output offset:0 atIndex:1];[compute useResource:texture usage:MTLResourceUsageRead];
        [compute dispatchThreads:MTLSizeMake(Width,Height,1) threadsPerThreadgroup:MTLSizeMake(8,4,1)];
        [compute endEncoding];if(!finish(command))return NO;
        const uint32_t *pixels=output.contents;
        for(unsigned i=0;i<Width*Height;i++)
            if(pixels[i*4]!=255||pixels[i*4+1]||pixels[i*4+2]||pixels[i*4+3]!=255)return NO;
        puts("raw texture and sampler IDs in an argument buffer: 2048/2048 sampled red pixels");return YES;
    }
    return NO;
}

int main(int argc,char **argv) {
    @autoreleasepool {
        REQUIRE(argc==1||argc==2||argc==4||argc==5);
        void *library=NULL;
        id<MTLDevice> device=nil;
        if(argc>=4){
            library=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
            id (*openDevice)(const char*,const char*,uint64_t,void(*)(const char*,const char*))=
                library?dlsym(library,"native_bridge_metal_open"):NULL;
            REQUIRE(openDevice);device=openDevice(argv[2],argv[3],0,NULL);
        }else device=MTLCreateSystemDefaultDevice();
        REQUIRE(device);printf("surface reuse device: %s\n",device.name.UTF8String);
        void (*nativeCounts)(uint64_t[4])=library?dlsym(library,"nmb_native_surface_counts"):NULL;
        void (*counts)(uint64_t[5])=library?dlsym(library,"native_bridge_metal_image_cache_counts"):NULL;
        uint64_t (*relieve)(void)=library?dlsym(library,"native_bridge_metal_relieve_memory"):NULL;
        id<MTLCommandQueue> queue=[device newCommandQueue];REQUIRE(queue);
        MTLTextureDescriptor *descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
            width:Width height:Height mipmapped:NO];
        descriptor.storageMode=MTLStorageModeShared;
        descriptor.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead|MTLTextureUsageShaderWrite;
        IOSurfaceRef surface=makeSurface();REQUIRE(surface);
        id<MTLTexture> a=[device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
        id<MTLTexture> b=[device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
        REQUIRE(a&&b&&a!=b&&a.parentTexture==nil&&b.parentTexture==nil);
        printf("argument buffer tier: %lu\n",(unsigned long)device.argumentBuffersSupport);
        if(@available(macOS 13.0,iOS 16.0,*)){
            if(device.argumentBuffersSupport==MTLArgumentBuffersTier2){
                REQUIRE(a.gpuResourceID._impl&&b.gpuResourceID._impl&&a.gpuResourceID._impl!=b.gpuResourceID._impl);
                uint64_t textureID=a.gpuResourceID._impl;
                MTLSamplerDescriptor *sd=[MTLSamplerDescriptor new];sd.supportArgumentBuffers=YES;
                id<MTLSamplerState> nearest=[device newSamplerStateWithDescriptor:sd];
                sd.minFilter=MTLSamplerMinMagFilterLinear;
                id<MTLSamplerState> linear=[device newSamplerStateWithDescriptor:sd];
                REQUIRE(nearest&&linear&&nearest.gpuResourceID._impl&&linear.gpuResourceID._impl);
                REQUIRE(nearest.gpuResourceID._impl!=linear.gpuResourceID._impl);
                uint64_t samplerID=nearest.gpuResourceID._impl;
                REQUIRE(samplerID==nearest.gpuResourceID._impl);
                REQUIRE(textureID==a.gpuResourceID._impl);
                puts("texture and sampler resource IDs: nonzero, stable and distinct");
            }
        }
        REQUIRE(readPixels(device,queue,b,a,0));
        puts("distinct IOSurface aliases: 2048/2048 red pixels; nil parents; resource IDs checked where supported");
        if(device.argumentBuffersSupport==MTLArgumentBuffersTier2&&(argc==2||argc==5))
            REQUIRE(readResourceIDs(device,queue,a,argv[argc-1]));
        REQUIRE(IOSurfaceLock(surface,0,NULL)==0);
        uint8_t *bytes=IOSurfaceGetBaseAddress(surface);size_t row=IOSurfaceGetBytesPerRow(surface);
        for(unsigned y=0;y<Height;y++)for(unsigned x=0;x<Width;x++){
            uint8_t *p=bytes+y*row+x*4;p[0]=0;p[1]=0;p[2]=255;p[3]=255;
        }
        REQUIRE(IOSurfaceUnlock(surface,0,NULL)==0);
        REQUIRE(readPixels(device,queue,b,nil,2));
        puts("CPU update after GPU completion: 2048/2048 blue pixels through the existing alias");
        a=nil;b=nil;
        id<MTLTexture> kept=[device newTextureWithDescriptor:descriptor iosurface:surface plane:0];REQUIRE(kept&&kept.parentTexture==nil);
        if(counts){uint64_t c[5]={0};counts(c);REQUIRE(c[0]>=2&&c[2]>=1&&c[2]<=16&&c[3]<=(64ull<<20));
            printf("surface image cache: hits=%llu misses=%llu held=%llu bytes=%llu\n",c[0],c[1],c[2],c[3]);}
        if(relieve)(void)relieve();
        if(counts){uint64_t c[5]={0};counts(c);REQUIRE(c[2]==0&&c[3]==0);}
        id<MTLTexture> peer=[device newTextureWithDescriptor:descriptor iosurface:surface plane:0];REQUIRE(peer);
        REQUIRE(readPixels(device,queue,peer,kept,1));
        puts(relieve?"memory relief with a live alias: 2048/2048 green pixels through a newly created peer":"live aliases: 2048/2048 green pixels through a newly created peer");
        if(counts){
            NSMutableArray *held=[NSMutableArray array];
            for(unsigned i=0;i<18;i++){
                IOSurfaceRef extra=makeSurface();REQUIRE(extra);
                id<MTLTexture> texture=[device newTextureWithDescriptor:descriptor iosurface:extra plane:0];
                CFRelease(extra);REQUIRE(texture);[held addObject:texture];
            }
            uint64_t c[5]={0};counts(c);REQUIRE(c[2]<=16&&c[3]<=(64ull<<20)&&c[4]>=3);
            REQUIRE(readPixels(device,queue,peer,kept,0));
            printf("bounded cache and live storage after LRU eviction: held=%llu bytes=%llu drops=%llu\n",c[2],c[3],c[4]);
            [held removeAllObjects];
        }
        descriptor.usage=MTLTextureUsageRenderTarget;
        id<MTLTexture> renderA=[device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
        id<MTLTexture> renderB=[device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
        REQUIRE(renderA&&renderB&&renderA!=renderB&&renderA.parentTexture==nil&&renderB.parentTexture==nil);
        REQUIRE(readPixels(device,queue,renderB,renderA,1));
        puts("render-target-only aliases: 2048/2048 green pixels without shader resource indices");
        renderA=nil;renderB=nil;kept=nil;peer=nil;if(relieve)(void)relieve();CFRelease(surface);
        if(nativeCounts){uint64_t n[4]={0};nativeCounts(n);printf("native IOSurface images=%llu views=%llu unsupported=%llu other layouts=%llu\n",n[0],n[1],n[2],n[3]);REQUIRE(n[0]>=1&&n[1]>=2);}
        puts("surface reuse checks passed");return 0;
    }
}
