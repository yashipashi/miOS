// Public Metal / IOSurface render and CPU readback. The program owns its surface.
// xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 -fobjc-arc \
//   -framework Foundation -framework IOKit -framework Metal -framework IOSurface metal-surface-check.m -o metal-surface-check
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurfaceRef.h>
#import <CoreVideo/CVPixelBuffer.h>
#import <Metal/Metal.h>
#include <dispatch/dispatch.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>
#include <dlfcn.h>
#include <time.h>

static unsigned Width = 64, Height = 32;
static BOOL paddedRows;
static BOOL storageTest;
static unsigned frameTest; // 1: direct; 2: draw+transfer; 3: 64 clipped draws; 4: transfer+CPU readback.

static uint64_t frameTime(void) {
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000+(uint64_t)t.tv_nsec/1000;
}
static int compareTimes(const void *a,const void *b) {
    uint64_t x=*(const uint64_t *)a,y=*(const uint64_t *)b;
    return (x>y)-(x<y);
}

static BOOL submit(id<MTLCommandBuffer> command, const char *phase)
{
	dispatch_semaphore_t finished = dispatch_semaphore_create(0);
	[command addCompletedHandler:^(id<MTLCommandBuffer> result) {
		(void)result;
		dispatch_semaphore_signal(finished);
	}];
	[command commit];
	if (dispatch_semaphore_wait(finished, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC))) {
		fprintf(stderr, "%s command timed out\n", phase);
		return NO;
	}
	if (command.status != MTLCommandBufferStatusCompleted) {
		fprintf(stderr, "%s command status %lu: %s\n", phase, (unsigned long)command.status,
		    command.error.localizedDescription.UTF8String ?: "no error provided");
		return NO;
	}
	return YES;
}

static BOOL verify(IOSurfaceRef surface, BOOL pattern)
{
	if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) != KERN_SUCCESS) return NO;
	const uint8_t *base = IOSurfaceGetBaseAddress(surface);
	size_t stride = IOSurfaceGetBytesPerRow(surface);
	unsigned mismatches = 0;
	if (base && stride >= Width * 4) {
		for (unsigned y = 0; y < Height; ++y) {
			for (unsigned x = 0; x < Width; ++x) {
				uint8_t expected[] = {255, 0, 0, 255}; // blue clear, BGRA bytes
				if (pattern) {
					expected[0] = ((x ^ y) & 1) ? 255 : 0;
					expected[1] = (y & 4) ? 255 : 0;
					expected[2] = (x & 8) ? 255 : 0;
				}
				if (memcmp(base + y * stride + x * 4, expected, 4)) ++mismatches;
			}
			if (paddedRows) {
				for (size_t x = Width * 4; x < stride; ++x)
					if (base[y * stride + x] != 0xa7) ++mismatches;
			}
		}
	} else {
		mismatches = Width * Height;
	}
	kern_return_t unlocked = IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
	printf("%s: %u/%d pixels matched\n", pattern ? "shader" : "clear", Width * Height - mismatches, Width * Height);
	return !mismatches && unlocked == KERN_SUCCESS;
}

/* The metal device's registryID is the entry Metal actually selected. The
 * project exposes the hardware-read BVNC on PVRGPU, above its PVRKM driver. */
static BOOL devonn_gpu(io_registry_entry_t entry)
{
	if (!entry || !IOObjectConformsTo(entry, "PVRGPU")) return NO;
	CFTypeRef property = IORegistryEntryCreateCFProperty(entry, CFSTR("BVNC"), kCFAllocatorDefault, 0);
	int64_t core = 0;
	BOOL numeric = property && CFGetTypeID(property) == CFNumberGetTypeID()
	    && CFNumberGetValue((CFNumberRef)property, kCFNumberSInt64Type, &core);
	if (property) CFRelease(property);
	return numeric && core == INT64_C(0x0023000301980065);
}

static io_registry_entry_t parent_of(io_registry_entry_t entry)
{
	io_registry_entry_t parent = IO_OBJECT_NULL;
	if (entry) IORegistryEntryGetParentEntry(entry, kIOServicePlane, &parent);
	return parent;
}

static BOOL devonn_metal_device(id<MTLDevice> device)
{
	if (!device || !device.registryID) return NO;
	io_service_t accelerator = IOServiceGetMatchingService(kIOMainPortDefault,
	    IORegistryEntryIDMatching(device.registryID));
	if (!accelerator) return NO;
	io_registry_entry_t driver = parent_of(accelerator);
	io_registry_entry_t hardware = parent_of(driver);
	BOOL matches = IOObjectConformsTo(accelerator, "IOAcceleratorES") && driver
	    && IOObjectConformsTo(driver, "PVRKM") && devonn_gpu(hardware);
	if (hardware) IOObjectRelease(hardware);
	if (driver) IOObjectRelease(driver);
	IOObjectRelease(accelerator);
	return matches;
}

static BOOL readback(id<MTLTexture> texture, IOSurfaceRef surface, BOOL imported, BOOL pattern)
{
	if (!imported) {
		if (IOSurfaceLock(surface, 0, NULL) != KERN_SUCCESS) return NO;
		[texture getBytes:IOSurfaceGetBaseAddress(surface) bytesPerRow:IOSurfaceGetBytesPerRow(surface)
		    fromRegion:MTLRegionMake2D(0, 0, Width, Height) mipmapLevel:0];
		if (IOSurfaceUnlock(surface, 0, NULL) != KERN_SUCCESS) return NO;
	}
	return verify(surface, pattern);
}

static int compute(id<MTLDevice> device, NSURL *libraryURL, BOOL required)
{
	if (!libraryURL) return required ? 8 : 0;
	NSError *error = nil;
	id<MTLLibrary> library = [device newLibraryWithURL:libraryURL error:&error];
	id<MTLFunction> function = [library newFunctionWithName:@"words"];
	if (!function) {
		if (required) fputs("Required Metal compute function 'words' is unavailable\n", stderr);
		return required ? 8 : 0; // Older surface-only fixtures have no compute function.
	}
	id<MTLComputePipelineState> pipeline = [device newComputePipelineStateWithFunction:function error:&error];
	if (!pipeline) { fprintf(stderr, "Metal compute pipeline: %s\n", error.localizedDescription.UTF8String); return 8; }
	enum { Count = 257 };
	id<MTLBuffer> buffer = [device newBufferWithLength:Count * sizeof(uint32_t) options:MTLResourceStorageModeShared];
	uint32_t *words = buffer.contents;
	if (!words) return 8;
	id<MTLCommandQueue> queue = [device newCommandQueue];
	for (uint32_t seed = 0; seed < 2; ++seed) {
		for (uint32_t i = 0; i < Count; ++i) words[i] = i ^ (seed * 0x12345u);
		id<MTLCommandBuffer> command = [queue commandBuffer];
		id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
		if (!encoder) return 8;
		[encoder setComputePipelineState:pipeline];
		[encoder setBuffer:buffer offset:0 atIndex:0];
		[encoder dispatchThreads:MTLSizeMake(Count, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
		[encoder endEncoding];
		if (!submit(command, "compute")) return 8;
		for (uint32_t i = 0; i < Count; ++i) {
			if (words[i] != (i ^ (seed * 0x12345u)) * 3u + 7u) {
				fprintf(stderr, "Metal compute mismatch seed=%u index=%u got=%u\n", seed, i, words[i]); return 8;
			}
		}
	}
	puts("Metal compute: both 257-word dispatches verified");
	return 0;
}

/* CPU changes after buffer creation must reach each dispatch. A retained read-only mapping
 * is a distinct case from an ordinary writable no-copy allocation. */
static int hostBuffers(id<MTLDevice> device, NSURL *libraryURL)
{
    NSError *error = nil;
    id<MTLLibrary> library = [device newLibraryWithURL:libraryURL error:&error];
    id<MTLFunction> reader = [library newFunctionWithName:@"read_words"];
    id<MTLFunction> writer = [library newFunctionWithName:@"words"];
    id<MTLComputePipelineState> readPipeline = [device newComputePipelineStateWithFunction:reader error:&error];
    id<MTLComputePipelineState> writePipeline = [device newComputePipelineStateWithFunction:writer error:&error];
    if (!readPipeline || !writePipeline) { fprintf(stderr, "Host-buffer pipeline: %s\n", error.localizedDescription.UTF8String); return 10; }
    enum { Count = 257 };
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    for (unsigned readOnly = 0; readOnly < 2; ++readOnly) {
        __block _Atomic(unsigned) released = 0;
        @autoreleasepool {
            uint32_t *source = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (source == MAP_FAILED) return 10;
            if (readOnly && mprotect(source, page, PROT_READ)) return 10;
            id<MTLBuffer> input = [device newBufferWithBytesNoCopy:source length:page
                options:MTLResourceStorageModeShared | (readOnly ? (1ul << 24) : 0)
                deallocator:^(void *bytes, NSUInteger length) { ++released; munmap(bytes, length); }];
            id<MTLBuffer> output = [device newBufferWithLength:Count * 4 options:MTLResourceStorageModeShared];
            if (!input || input.contents != source || !output.contents) return 10;
            id<MTLCommandQueue> queue = [device newCommandQueue];
            for (unsigned seed = 0; seed < 2; ++seed) {
                if (readOnly && mprotect(source, page, PROT_READ | PROT_WRITE)) return 10;
                for (unsigned i = 0; i < Count; ++i) source[i] = i ^ (seed * 0x13579u);
                if (readOnly && mprotect(source, page, PROT_READ)) return 10;
                memset(output.contents, 0xcc, Count * 4);
                id<MTLCommandBuffer> command = [queue commandBuffer];
                id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
                if (!encoder) return 10;
                [encoder setComputePipelineState:readOnly ? readPipeline : writePipeline];
                [encoder setBuffer:input offset:0 atIndex:0];
                if (readOnly) [encoder setBuffer:output offset:0 atIndex:1];
                [encoder dispatchThreads:MTLSizeMake(Count, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                [encoder endEncoding];
                if (!submit(command, "host buffer")) return 10;
                const uint32_t *got = readOnly ? output.contents : source;
                for (unsigned i = 0; i < Count; ++i) {
                    uint32_t original = i ^ (seed * 0x13579u);
                    uint32_t expected = readOnly ? original * 5u + 11u : original * 3u + 7u;
                    if (got[i] != expected || (readOnly && source[i] != original)) {
                        fprintf(stderr, "Host-buffer readOnly=%u seed=%u index=%u got=%u expected=%u\n",
                            readOnly, seed, i, got[i], expected); return 10;
                    }
                }
            }
        }
        // Completed commands may retire their last owner on the completion thread.
        for (unsigned wait = 0; !released && wait < 200; ++wait) usleep(10000);
        if (released != 1) { fprintf(stderr, "Host-buffer deallocator count: %u\n", released); return 10; }
        printf("Metal %s no-copy buffer: both 257-word dispatches and final deallocator verified\n",
            readOnly ? "read-only" : "writable");
    }
    return 0;
}

/* Each generated level is read back and checked against the four source texels above it.
 * RGBA and BGRA exercise both byte orders through the physical device's linear filter. */
static int mipmaps(id<MTLDevice> device)
{
    const MTLPixelFormat formats[] = {MTLPixelFormatRGBA8Unorm, MTLPixelFormatBGRA8Unorm};
    for (unsigned f = 0; f < 2; ++f) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:formats[f]
            width:8 height:8 mipmapped:YES];
        d.storageMode = MTLStorageModeShared;
        d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        id<MTLTexture> texture = [device newTextureWithDescriptor:d];
        if (!texture || texture.mipmapLevelCount != 4) return 9;
        uint8_t above[8 * 8 * 4], got[8 * 8 * 4];
        for (unsigned i = 0; i < sizeof above; ++i)
            above[i] = (uint8_t)((i / 4 % 8) * 37 + (i / 32) * 59 + (i % 4) * 83);
        [texture replaceRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 withBytes:above bytesPerRow:32];
        id<MTLCommandQueue> queue = [device newCommandQueue];
        id<MTLCommandBuffer> command = [queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [command blitCommandEncoder];
        if (!blit) return 9;
        [blit generateMipmapsForTexture:texture];
        [blit endEncoding];
        if (!submit(command, "mipmaps")) return 9;
        [texture getBytes:got bytesPerRow:32 fromRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0];
        if (memcmp(above, got, sizeof above)) { fputs("Mipmap generation changed level zero\n", stderr); return 9; }
        unsigned checked = 64;
        for (unsigned level = 1; level < 4; ++level) {
            unsigned side = 8 >> level, wide = side * 2;
            [texture getBytes:got bytesPerRow:side * 4
                fromRegion:MTLRegionMake2D(0, 0, side, side) mipmapLevel:level];
            for (unsigned y = 0; y < side; ++y) for (unsigned x = 0; x < side; ++x)
                for (unsigned c = 0; c < 4; ++c) {
                    unsigned at = ((2 * y) * wide + 2 * x) * 4 + c;
                    unsigned sum = above[at] + above[at + 4] + above[at + wide * 4] + above[at + wide * 4 + 4];
                    int error4 = (int)got[(y * side + x) * 4 + c] * 4 - (int)sum;
                    if (abs(error4) > 4) {
                        fprintf(stderr, "Mipmap format %lu level %u (%u,%u) channel %u: %u against %.2f\n",
                            (unsigned long)formats[f], level, x, y, c, got[(y * side + x) * 4 + c], sum / 4.0);
                        return 9;
                    }
                }
            checked += side * side;
            memcpy(above, got, side * side * 4);
        }
        printf("Metal mipmaps format %lu: %u/85 texels verified across all four levels\n",
            (unsigned long)formats[f], checked);
    }
    return 0;
}

static int render(id<MTLDevice> device, IOSurfaceRef surface, NSURL *libraryURL, BOOL imported)
{
	id<MTLCommandQueue> queue = [device newCommandQueue];
	MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	    width:Width height:Height mipmapped:NO];
	descriptor.usage = MTLTextureUsageRenderTarget;
	if (storageTest) descriptor.usage |= MTLTextureUsageShaderWrite;
	descriptor.storageMode = MTLStorageModeShared;
	id<MTLTexture> texture = imported ? [device newTextureWithDescriptor:descriptor iosurface:surface plane:0]
	    : [device newTextureWithDescriptor:descriptor];
	if (!queue || !texture) { fprintf(stderr, "Metal queue or IOSurface texture unavailable\n"); return 3; }
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	MTLRenderPassColorAttachmentDescriptor *color = pass.colorAttachments[0];
	color.texture = texture;
	color.loadAction = MTLLoadActionClear;
	color.clearColor = MTLClearColorMake(0, 0, 1, 1);
	color.storeAction = MTLStoreActionStore;
	id<MTLCommandBuffer> command = [queue commandBuffer];
	id<MTLRenderCommandEncoder> encoder = [command renderCommandEncoderWithDescriptor:pass];
	if (!encoder) { fprintf(stderr, "Metal clear encoder unavailable\n"); return 4; }
	[encoder endEncoding];
	if (!submit(command, "clear") || !readback(texture, surface, imported, NO)) return 4;

	NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\n"
	    "vertex float4 vmain(uint v [[vertex_id]]) {\n"
	    "  const float2 vtx[] = {float2(-1,-1),float2(3,-1),float2(-1,3)};\n"
	    "  return float4(vtx[v],0,1); }\n"
	    "fragment float4 fmain(float4 p [[position]]) {\n"
	    "  uint x=uint(p.x), y=uint(p.y);\n"
	    "  return float4((x&8u)!=0,(y&4u)!=0,((x^y)&1u)!=0,1); }\n";
	NSError *error = nil;
	id<MTLLibrary> library = libraryURL ? [device newLibraryWithURL:libraryURL error:&error]
	    : [device newLibraryWithSource:source options:nil error:&error];
	if (!library) { fprintf(stderr, "Metal library: %s\n", error.localizedDescription.UTF8String ?: "unavailable"); return 5; }
	if (storageTest) {
		id<MTLFunction> function = [library newFunctionWithName:@"fill_bgra"];
		id<MTLComputePipelineState> compute = function ? [device newComputePipelineStateWithFunction:function error:&error] : nil;
		if (!compute) { fprintf(stderr, "BGRA storage pipeline: %s\n", error.localizedDescription.UTF8String ?: "missing fixture"); return 8; }
		command = [queue commandBuffer];
		id<MTLComputeCommandEncoder> writer = [command computeCommandEncoder];
		[writer setComputePipelineState:compute];
		[writer setTexture:texture atIndex:0];
		[writer dispatchThreads:MTLSizeMake(Width, Height, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
		[writer endEncoding];
		if (!submit(command, "BGRA storage") || !readback(texture, surface, imported, YES)) {
			const uint8_t *sample = IOSurfaceGetBaseAddress(surface);
			fprintf(stderr, "BGRA storage first pixel: %u,%u,%u,%u\n", sample[0], sample[1], sample[2], sample[3]);
			return 8;
		}
	}
	MTLRenderPipelineDescriptor *pipeline = [MTLRenderPipelineDescriptor new];
	pipeline.vertexFunction = [library newFunctionWithName:@"vmain"];
	pipeline.fragmentFunction = [library newFunctionWithName:@"fmain"];
	pipeline.colorAttachments[0].pixelFormat = descriptor.pixelFormat;
	id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:pipeline error:&error];
	if (!state) { fprintf(stderr, "Metal pipeline: %s\n", error.localizedDescription.UTF8String ?: "unavailable"); return 5; }
	command = [queue commandBuffer];
	encoder = [command renderCommandEncoderWithDescriptor:pass];
	if (!encoder) { fprintf(stderr, "Metal draw encoder unavailable\n"); return 6; }
	[encoder setRenderPipelineState:state];
	[encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	[encoder endEncoding];
	return submit(command, "shader") && readback(texture, surface, imported, YES) ? 0 : 6;
}

// Measure a real three-frame ring. Completion is the resource-reuse boundary;
// the CPU never overwrites a surface that still belongs to the GPU.
static int frames(id<MTLDevice> device,NSURL *libraryURL) {
    enum { Count=120, Ring=3, Warm=6 };
    Width=1080;Height=2400;
    NSError *error=nil;
    uint64_t setup=frameTime();
    id<MTLLibrary> library=[device newLibraryWithURL:libraryURL error:&error];
    MTLRenderPipelineDescriptor *pipelineInfo=[MTLRenderPipelineDescriptor new];
    pipelineInfo.vertexFunction=[library newFunctionWithName:@"vmain"];
    pipelineInfo.fragmentFunction=[library newFunctionWithName:@"fmain"];
    pipelineInfo.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    id<MTLRenderPipelineState> pipeline=[device newRenderPipelineStateWithDescriptor:pipelineInfo error:&error];
    if(!pipeline){fprintf(stderr,"Frame pipeline: %s\n",error.localizedDescription.UTF8String);return 8;}
    printf("Frame pipeline creation: %llu us\n",(unsigned long long)(frameTime()-setup));fflush(stdout);
    IOSurfaceRef surfaces[Ring]={0};
    id<MTLTexture> output[Ring]={nil},scratch[Ring]={nil};
    id<MTLCommandBuffer> pending[Ring]={nil};
    dispatch_semaphore_t done[Ring];
    for(unsigned n=0;n<Ring;n++){
        done[n]=dispatch_semaphore_create(0);
        NSDictionary *properties=@{(__bridge NSString *)kIOSurfaceWidth:@(Width),(__bridge NSString *)kIOSurfaceHeight:@(Height),
            (__bridge NSString *)kIOSurfaceBytesPerElement:@4,(__bridge NSString *)kIOSurfacePixelFormat:@(kCVPixelFormatType_32BGRA)};
        surfaces[n]=IOSurfaceCreate((__bridge CFDictionaryRef)properties);
        MTLTextureDescriptor *d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:Width height:Height mipmapped:NO];
        d.storageMode=MTLStorageModeShared;d.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
        output[n]=[device newTextureWithDescriptor:d iosurface:surfaces[n] plane:0];
        if(frameTest==2||frameTest==4){d.storageMode=frameTest==4?MTLStorageModeShared:MTLStorageModePrivate;scratch[n]=[device newTextureWithDescriptor:d];}
        if(!output[n]||((frameTest==2||frameTest==4)&&!scratch[n]))return 8;
    }
    id<MTLCommandQueue> queue=[device newCommandQueue];
    uint64_t *latencies=calloc(Count,sizeof(uint64_t)),commits[Count]={0};
    uint8_t *readBytes=frameTest==4?malloc(Width*Height*4):NULL;
    if(!latencies||(frameTest==4&&!readBytes))return 8;
    uint64_t began=frameTime(),warmEnd=began;
    for(unsigned f=0;f<Count;f++){@autoreleasepool{
        unsigned slot=f%Ring;
        if(pending[slot]){
            if(dispatch_semaphore_wait(done[slot],dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC)))return 9;
            if(pending[slot].status!=MTLCommandBufferStatusCompleted){fprintf(stderr,"Frame %u: %s\n",f-Ring,pending[slot].error.localizedDescription.UTF8String);return 9;}
            if(readBytes){
                [scratch[slot] getBytes:readBytes bytesPerRow:Width*4 fromRegion:MTLRegionMake2D(0,0,Width,Height) mipmapLevel:0];
                for(unsigned y=0;y<Height;y+=113)for(unsigned x=0;x<Width;x+=79){
                    uint8_t expected[4]={((x^y)&1)?255:0,(y&4)?255:0,(x&8)?255:0,255};
                    if(memcmp(readBytes+(y*Width+x)*4,expected,4)){fprintf(stderr,"Frame readback mismatch %u at %u,%u\n",f-Ring,x,y);return 10;}
                }
            }
        }
        if(f==Warm)warmEnd=frameTime();
        const uint64_t start=frameTime();
        MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=scratch[slot]?:output[slot];
        pass.colorAttachments[0].loadAction=MTLLoadActionDontCare;pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        id<MTLCommandBuffer> command=[queue commandBuffer];
        id<MTLRenderCommandEncoder> render=[command renderCommandEncoderWithDescriptor:pass];
        [render setRenderPipelineState:pipeline];
        if(frameTest==3){
            for(unsigned y=0;y<8;y++)for(unsigned x=0;x<8;x++){
                NSUInteger x0=Width*x/8,x1=Width*(x+1)/8,y0=Height*y/8,y1=Height*(y+1)/8;
                [render setScissorRect:(MTLScissorRect){x0,y0,x1-x0,y1-y0}];
                [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            }
        }else [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [render endEncoding];
        if(scratch[slot]){
            id<MTLBlitCommandEncoder> blit=[command blitCommandEncoder];
            [blit copyFromTexture:scratch[slot] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(Width,Height,1)
                toTexture:output[slot] destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
            [blit endEncoding];
        }
        dispatch_semaphore_t finished=done[slot];
        [command addCompletedHandler:^(id<MTLCommandBuffer> cb){(void)cb;latencies[f]=frameTime()-start;dispatch_semaphore_signal(finished);}];
        uint64_t commit=frameTime();[command commit];commits[f]=frameTime()-commit;pending[slot]=command;
    }}
    for(unsigned n=0;n<Ring;n++){
        if(dispatch_semaphore_wait(done[n],dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC)))return 9;
        if(pending[n].status!=MTLCommandBufferStatusCompleted){fprintf(stderr,"Final frame: %s\n",pending[n].error.localizedDescription.UTF8String);return 9;}
    }
    uint64_t elapsed=frameTime()-warmEnd;
    qsort(latencies+Warm,Count-Warm,sizeof(uint64_t),compareTimes);qsort(commits+Warm,Count-Warm,sizeof(uint64_t),compareTimes);
    printf("Frames %s: %u at %ux%u, three in flight; %.2f fps; latency p50=%llu p95=%llu max=%llu us; commit p50=%llu p95=%llu max=%llu us\n",
        frameTest==4?"blit+readback":frameTest==3?"64 draws":frameTest==2?"draw+blit":"direct",Count-Warm,Width,Height,(Count-Warm)*1e6/(double)elapsed,
        (unsigned long long)latencies[Warm+(Count-Warm)/2],(unsigned long long)latencies[Warm+(Count-Warm)*95/100],(unsigned long long)latencies[Count-1],
        (unsigned long long)commits[Warm+(Count-Warm)/2],(unsigned long long)commits[Warm+(Count-Warm)*95/100],(unsigned long long)commits[Count-1]);fflush(stdout);
    BOOL correct=YES;for(unsigned n=0;n<Ring;n++){correct=verify(surfaces[n],YES)&&correct;CFRelease(surfaces[n]);}
    free(readBytes);free(latencies);return correct?0:10;
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		BOOL devonn = NO;
		BOOL imported = YES;
		BOOL requireCompute = NO;
		NSURL *libraryURL = nil;
		const char *frontend = NULL, *loader = NULL, *cache = NULL;
		for (int i = 1; i < argc; ++i) {
			if (!strcmp(argv[i], "--devonn") && !devonn) devonn = YES;
			else if (!strcmp(argv[i], "--texture")) imported = NO;
			else if (!strcmp(argv[i], "--padded")) { paddedRows = YES; Width = 61; Height = 31; }
			else if (!strcmp(argv[i], "--storage")) storageTest = YES;
			else if (!strcmp(argv[i], "--frames-direct")) frameTest = 1;
			else if (!strcmp(argv[i], "--frames-blit")) frameTest = 2;
			else if (!strcmp(argv[i], "--frames-layers")) frameTest = 3;
			else if (!strcmp(argv[i], "--frames-readback")) frameTest = 4;
			else if (!strcmp(argv[i], "--require-compute")) requireCompute = YES;
			else if (!strcmp(argv[i], "--metallib") && !libraryURL && i + 1 < argc)
				libraryURL = [NSURL fileURLWithPath:@(argv[++i])];
			else if (!strcmp(argv[i], "--frontend") && !frontend && i + 1 < argc) frontend = argv[++i];
			else if (!strcmp(argv[i], "--loader") && !loader && i + 1 < argc) loader = argv[++i];
			else if (!strcmp(argv[i], "--cache") && !cache && i + 1 < argc) cache = argv[++i];
			else {
				fprintf(stderr, "usage: metal-surface-check [--devonn] [--texture|--padded|--storage|--frames-direct|--frames-blit|--frames-layers|--frames-readback] [--metallib FILE] [--require-compute] [--frontend DYLIB --loader ICD --cache DIR]\n");
				return 1;
			}
		}
		if (frontend && (!loader || !cache || devonn)) {
			fputs("Private frontend requires loader/cache and cannot assert system GPU discovery\n", stderr);
			return 1;
		}
		if (devonn) {
			io_service_t hardware = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PVRGPU"));
			printf("PowerVR hardware BVNC 35.3.408.101: %s\n",
			    devonn_gpu(hardware) ? "observed on PVRGPU" : "unavailable");
			if (hardware) IOObjectRelease(hardware);
		}
		id<MTLDevice> device = MTLCreateSystemDefaultDevice();
		if (frontend) {
			void *library = dlopen(frontend, RTLD_NOW | RTLD_LOCAL);
			id (*openDevice)(const char *, const char *, uint64_t, void (*)(const char *, const char *)) =
			    library ? dlsym(library, "native_bridge_metal_open") : NULL;
			if (!openDevice) { fprintf(stderr, "Metal frontend load: %s\n", dlerror()); return 2; }
			device = openDevice(loader, cache, 0, NULL);
			printf("Process-private frontend: %s\n", device ? "opened" : "refused");
			if (!device) {
				uint64_t (*problem)(char *, size_t) = dlsym(library, "native_bridge_metal_first_problem");
				char reason[2048] = {0};
				if (problem) problem(reason, sizeof reason);
				fprintf(stderr, "Metal frontend: %s\n", reason);
			}
		}
		if (!device) { puts("No system Metal device"); return 2; }
		printf("Metal device: %s (registry ID %llu)\n", device.name.UTF8String, device.registryID);
		if (devonn && !devonn_metal_device(device)) {
			fputs("System Metal device could not be tied to the devonn accelerator and physical core\n", stderr);
			return 7;
		}
		if(frameTest){
            if(!libraryURL||paddedRows||storageTest)return 1;
            int result=frames(device,libraryURL);
            if(frontend){
                void *image=dlopen(frontend,RTLD_NOW|RTLD_NOLOAD);
                size_t (*telemetry)(char *,size_t)=image?dlsym(image,"native_bridge_metal_telemetry"):NULL;
                if(telemetry){
                    char report[16384]={0};telemetry(report,sizeof report);char *save=NULL;
                    for(char *line=strtok_r(report,"\n",&save);line;line=strtok_r(NULL,"\n",&save))
                        if((strchr("TJGLN",line[0])&&line[1]==' ')||!strncmp(line,"RT2 ",4))printf("Frame telemetry: %s\n",line);
                }
            }
            return result;
        }
		NSMutableDictionary *properties = [@{
			(__bridge NSString *)kIOSurfaceWidth: @(Width), (__bridge NSString *)kIOSurfaceHeight: @(Height),
			(__bridge NSString *)kIOSurfaceBytesPerElement: @4, (__bridge NSString *)kIOSurfacePixelFormat: @(kCVPixelFormatType_32BGRA)
		} mutableCopy];
		if (paddedRows) properties[(__bridge NSString *)kIOSurfaceBytesPerRow] = @320;
		IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)properties);
		if (!surface) { fprintf(stderr, "IOSurface allocation failed\n"); return 3; }
		if (paddedRows) {
			if (IOSurfaceLock(surface, 0, NULL) != KERN_SUCCESS) return 3;
			memset(IOSurfaceGetBaseAddress(surface), 0xa7, IOSurfaceGetAllocSize(surface));
			if (IOSurfaceUnlock(surface, 0, NULL) != KERN_SUCCESS) return 3;
		}
		int result = compute(device, libraryURL, requireCompute);
		if (!result && libraryURL) result = hostBuffers(device, libraryURL);
		if (!result) result = mipmaps(device);
		if (!result) result = render(device, surface, libraryURL, imported);
		CFRelease(surface);
		return result;
	}
}
