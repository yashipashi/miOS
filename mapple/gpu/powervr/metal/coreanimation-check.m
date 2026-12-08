// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the phone's own CoreAnimation Metal renderer on the private device.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#import <QuartzCore/QuartzCore.h>

@interface MappleCARenderer : NSObject
+ (instancetype)rendererWithMTLTexture:(id<MTLTexture>)texture options:(NSDictionary *)options;
@property CALayer *layer;
@property CGRect bounds;
- (void)beginFrameAtTime:(CFTimeInterval)time timeStamp:(const void *)stamp;
- (void)addUpdateRect:(CGRect)rect;
- (void)render;
- (void)endFrame;
@end
#import <CoreGraphics/CoreGraphics.h>
#import <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <string.h>

@protocol MappleMetalPlugin
- (id)initWithAcceleratorPort:(io_service_t)port;
@end
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static uint64_t frame_time(void) {struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000000+t.tv_nsec/1000;}
static int time_order(const void *a,const void *b) {uint64_t x=*(const uint64_t *)a,y=*(const uint64_t *)b;return (x>y)-(x<y);}
static CGImageRef solid_image(CGColorSpaceRef colors,uint8_t red,uint8_t green,uint8_t blue){
    uint8_t bytes[128*128*4];for(unsigned n=0;n<128*128;n++){bytes[n*4]=red;bytes[n*4+1]=green;bytes[n*4+2]=blue;bytes[n*4+3]=255;}
    CFDataRef data=CFDataCreate(NULL,bytes,sizeof bytes);CGDataProviderRef provider=CGDataProviderCreateWithCFData(data);
    CGImageRef image=CGImageCreate(128,128,8,32,128*4,colors,kCGImageAlphaPremultipliedLast|kCGBitmapByteOrder32Big,provider,NULL,NO,kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);CFRelease(data);return image;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        BOOL packed=argc>1&&!strcmp(argv[argc-1],"--frames-packed");
        BOOL effects=argc>1&&!strcmp(argv[argc-1],"--frames-effects");
        BOOL longRun=argc>1&&!strcmp(argv[argc-1],"--frames-textures-long");
        BOOL textured=effects||packed||longRun||(argc>1&&!strcmp(argv[argc-1],"--frames-textures"));
        BOOL frameMode=textured||(argc>1&&!strcmp(argv[argc-1],"--frames"));
        void *library = NULL;
        id<MTLDevice> device = nil;
        if((argc==2||argc==3) && !strcmp(argv[1],"--native"))device=MTLCreateSystemDefaultDevice();
        else if(argc==3 && !strcmp(argv[1],"--bundle")) {
            NSBundle *bundle=[NSBundle bundleWithPath:[NSString stringWithUTF8String:argv[2]]];
            NSError *error=nil;
            if(![bundle loadAndReturnError:&error]) {fprintf(stderr,"Bundle: %s\n",error.localizedDescription.UTF8String);return 2;}
            io_service_t port=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("PVRKM"));
            if(!port) return 2;
            device=(id)[(id<MappleMetalPlugin>)[bundle.principalClass alloc] initWithAcceleratorPort:port];
            IOObjectRelease(port);
            library=dlopen(bundle.executablePath.fileSystemRepresentation,RTLD_NOW|RTLD_LOCAL);
            if(device) printf("Metal bundle device: %s, registry %llu\n",device.name.UTF8String,(unsigned long long)device.registryID);
        } else {
            if(argc!=4 && !(argc==5&&frameMode)) return 1;
            library=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
            if(!library) {fprintf(stderr,"%s\n",dlerror());return 2;}
            id (*openDevice)(const char *,const char *,uint64_t,void (*)(const char *,const char *))=dlsym(library,"native_bridge_metal_open");
            device=openDevice?openDevice(argv[2],argv[3],0,NULL):nil;
        }
        if (!device) return 2;
        Class rendererClass = NSClassFromString(@"CARenderer");
        if (!rendererClass || ![rendererClass respondsToSelector:@selector(rendererWithMTLTexture:options:)]) {
            puts("The phone's QuartzCore does not expose CARenderer Metal rendering"); return 8;
        }
        unsigned Width=frameMode?1080:64,Height=frameMode?2400:32;
        CGRect bounds = CGRectMake(0, 0, Width, Height);
        NSDictionary *properties = @{
            (__bridge NSString *)kIOSurfaceWidth: @(Width), (__bridge NSString *)kIOSurfaceHeight: @(Height),
            (__bridge NSString *)kIOSurfaceBytesPerElement: @4,
            (__bridge NSString *)kIOSurfacePixelFormat: @(UINT32_C(0x42475241))
        };
        if(packed){NSMutableDictionary *p=[properties mutableCopy];p[(__bridge NSString *)kIOSurfaceBytesPerRow]=@(Width*4);properties=p;}
        IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)properties);
        if (!surface) return 3;
        MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
            width:Width height:Height mipmapped:NO];
        descriptor.storageMode = MTLStorageModeShared;
        descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        id<MTLTexture> texture = [device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
        id<MTLCommandQueue> queue = [device newCommandQueue];
        id<MTLCommandBuffer> command = [queue commandBuffer];
        if (!texture || !command) return 3;
        CALayer *root = [CALayer layer];root.frame=bounds;
        CGColorSpaceRef colors=CGColorSpaceCreateDeviceRGB();
        CGColorRef blue=CGColorCreate(colors,(CGFloat[]){0,0,1,1});
        CGColorRef red=CGColorCreate(colors,(CGFloat[]){1,0,0,1});
        CGColorRef green=CGColorCreate(colors,(CGFloat[]){0,1,0,1});
        root.backgroundColor=blue;
        CALayer *stripe=[CALayer layer];stripe.frame=CGRectMake(0,0,Width/2,Height);stripe.backgroundColor=red;
        CALayer *blend=[CALayer layer];blend.frame=CGRectMake(Width*3/4,0,Width/4,Height);blend.backgroundColor=green;blend.opacity=0.5;
        if(textured){
            CGImageRef a=solid_image(colors,0,0,255),b=solid_image(colors,255,0,0),c=solid_image(colors,0,255,0);
            root.contents=(__bridge id)a;stripe.contents=(__bridge id)b;blend.contents=(__bridge id)c;
            CGImageRelease(a);CGImageRelease(b);CGImageRelease(c);
        }
        if(effects){
            // Public layer effects exercise offscreen passes and masking. The
            // interior keeps the independently authored stripe/blend pattern.
            root.shouldRasterize=YES;root.rasterizationScale=1;
            CALayer *mask=[CALayer layer];mask.frame=bounds;
            CGColorRef white=CGColorCreate(colors,(CGFloat[]){1,1,1,1});
            mask.backgroundColor=white;CGColorRelease(white);
            mask.cornerRadius=32;mask.masksToBounds=YES;root.mask=mask;
            stripe.cornerRadius=32;stripe.masksToBounds=YES;
        }
        [root addSublayer:stripe];[root addSublayer:blend];CGColorRelease(blue);CGColorRelease(red);CGColorRelease(green);CGColorSpaceRelease(colors);
        MappleCARenderer *renderer=(id)[rendererClass rendererWithMTLTexture:texture options:@{@"kCARendererMetalCommandQueue":queue}];
        if (!renderer) return 8;
        renderer.layer=root;renderer.bounds=bounds;[CATransaction flush];
        puts("Rendering the phone's CoreAnimation layer tree");fflush(stdout);
        unsigned count=longRun?1200:frameMode?120:1;
        uint64_t times[1200]={0};
        for(unsigned f=0;f<count;f++){@autoreleasepool{
            [CATransaction begin];[CATransaction setDisableActions:YES];
            stripe.frame=CGRectMake(f+1==count?0:-(int)(f%8),0,Width/2,Height);
            [CATransaction commit];[CATransaction flush];
            uint64_t start=frame_time();
            [renderer beginFrameAtTime:CACurrentMediaTime() timeStamp:NULL];
            [renderer addUpdateRect:bounds];[renderer render];[renderer endFrame];
            command=[queue commandBuffer];
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            [command addCompletedHandler:^(id<MTLCommandBuffer> cb) { (void)cb; dispatch_semaphore_signal(done); }];
            [command commit];
            if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC))) return 4;
            if (command.status != MTLCommandBufferStatusCompleted) {
                fprintf(stderr, "CoreAnimation Metal command: %s\n", command.error.localizedDescription.UTF8String); return 4;
            }
            times[f]=frame_time()-start;
        }}
        if(frameMode){
            uint64_t total=0;for(unsigned f=6;f<count;f++)total+=times[f];
            qsort(times+6,count-6,sizeof(uint64_t),time_order);
            printf("CoreAnimation %sframes: %u at %ux%u row=%zu; %.2f fps; p50=%llu p95=%llu max=%llu us\n",effects?"masked rasterized ":packed?"packed textured ":textured?"textured ":"",count-6,Width,Height,IOSurfaceGetBytesPerRow(surface),
                (count-6)*1e6/(double)total,(unsigned long long)times[6+(count-6)/2],
                (unsigned long long)times[6+(count-6)*95/100],(unsigned long long)times[count-1]);fflush(stdout);
        }
        if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL)) return 4;
        const uint8_t *bytes = IOSurfaceGetBaseAddress(surface);
        size_t row = IOSurfaceGetBytesPerRow(surface);
        unsigned bad = 0,checked=0;
        for (unsigned x = Width/8; x < Width; x += Width*3/8) {
            const uint8_t *pixel = bytes + x * 4;
            printf("CoreAnimation pixel x=%u: %u,%u,%u,%u\n", x, pixel[0], pixel[1], pixel[2], pixel[3]);
        }
        for (unsigned y = 0; y < Height; ++y) for (unsigned x = 0; x < Width; ++x) {
            // Exclude the rounded mask's edge; its antialias coverage is not
            // part of this test's colour reference. All interior pixels count.
            if(effects&&(x<64||x>=Width-64||y<64||y>=Height-64))continue;
            ++checked;
            const uint8_t expected[4] = {x < Width/2 ? 0 : (x < Width*3/4 ? 255 : 128), x >= Width*3/4 ? 128 : 0, x < Width/2 ? 255 : 0, 255};
            const uint8_t *pixel = bytes + y * row + x * 4;
            for (unsigned c = 0; c < 4; ++c) if (abs((int)pixel[c] - expected[c]) > 1) { ++bad; break; }
        }
        IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
        char status[2048] = {0};
        size_t (*report)(char *, size_t) = library?dlsym(library, "native_bridge_metal_status"):NULL;
        if (report) report(status, sizeof status);
        printf("CoreAnimation pixels: %u/%u matched; Metal %s\n", checked - bad, checked, status);
        if(frameMode&&library){
            size_t (*telemetry)(char *,size_t)=dlsym(library,"native_bridge_metal_telemetry");
            if(telemetry){char text[16384]={0};telemetry(text,sizeof text);char *save=NULL;
                for(char *line=strtok_r(text,"\n",&save);line;line=strtok_r(NULL,"\n",&save))
                    if((strchr("TJGLN",line[0])&&line[1]==' ')||!strncmp(line,"NI ",3)||!strncmp(line,"RT2 ",4))printf("Frame telemetry: %s\n",line);
            }
        }
        CFRelease(surface);
        return bad ? 5 : 0;
    }
}
