// SPDX-License-Identifier: MIT
// Owned execution and performance check for ordered, implicit framebuffer inputs.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"fetch check failed at %d: %s\n",__LINE__,#x);return 1;}}while(0)
static uint64_t now(void){return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);}
static BOOL finish(id<MTLCommandBuffer> cb){
 dispatch_semaphore_t done=dispatch_semaphore_create(0);
 [cb addCompletedHandler:^(id<MTLCommandBuffer> result){(void)result;dispatch_semaphore_signal(done);}];
 [cb commit];return !dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,8*NSEC_PER_SEC))&&cb.status==MTLCommandBufferStatusCompleted;
}
static uint64_t copied(void *library){
 size_t(*report)(char*,size_t)=library?dlsym(library,"native_bridge_metal_telemetry"):NULL;if(!report)return UINT64_MAX;
 char text[32768]={0};report(text,sizeof text);const char *p=strstr(text,"RT2 copy-feedback ");unsigned long long n=0,bytes=0;
 return p&&sscanf(p,"RT2 copy-feedback %llu/%llu",&n,&bytes)==2?bytes:UINT64_MAX;
}
static BOOL livePasses(void *library,unsigned long long out[3]) {
 size_t(*report)(char*,size_t)=library?dlsym(library,"native_bridge_metal_telemetry"):NULL;if(!report)return NO;
 char text[32768]={0};report(text,sizeof text);const char *p=strstr(text,"RT2 native-pass-live ");
 return p&&sscanf(p,"RT2 native-pass-live %llu/%llu/%llu",out,out+1,out+2)==3;
}
int main(int argc,char **argv){@autoreleasepool{
 CHECK(argc==2||argc==5||argc==6);BOOL baseline=argc==6&&!strcmp(argv[5],"--baseline");
 void *frontend=NULL;id<MTLDevice> device=nil;NSString *shader=nil;
 if(argc>=5){frontend=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);id(*open)(const char*,const char*,uint64_t,void(*)(const char*,const char*))=frontend?dlsym(frontend,"native_bridge_metal_open"):NULL;CHECK(open);device=open(argv[2],argv[3],0,NULL);shader=@(argv[4]);}
 else {device=MTLCreateSystemDefaultDevice();shader=@(argv[1]);}
 CHECK(device);printf("fetch device: %s\n",device.name.UTF8String);NSError *error=nil;
 id<MTLLibrary> library=[device newLibraryWithURL:[NSURL fileURLWithPath:shader] error:&error];CHECK(library);
 MTLRenderPipelineDescriptor *pipeline=[MTLRenderPipelineDescriptor new];pipeline.vertexFunction=[library newFunctionWithName:@"fetch_vertex"];pipeline.fragmentFunction=[library newFunctionWithName:@"fetch_increment"];pipeline.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
 id<MTLRenderPipelineState> state=[device newRenderPipelineStateWithDescriptor:pipeline error:&error];CHECK(state);
 enum{W=1080,H=2400,DRAWS=64,FRAMES=30};NSUInteger row=W*4;
 MTLTextureDescriptor *d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO];d.usage=MTLTextureUsageRenderTarget;d.storageMode=MTLStorageModePrivate;
 id<MTLTexture> texture=[device newTextureWithDescriptor:d];id<MTLCommandQueue> queue=[device newCommandQueue];CHECK(texture&&queue);
 uint64_t start=0,bytes=copied(frontend);
 for(unsigned frame=0;frame<FRAMES+2;frame++){@autoreleasepool{
  if(frame==2)start=now();
  MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.colorAttachments[0].texture=texture;pass.colorAttachments[0].loadAction=MTLLoadActionClear;pass.colorAttachments[0].storeAction=MTLStoreActionStore;pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
  id<MTLCommandBuffer> cb=[queue commandBuffer];id<MTLRenderCommandEncoder> render=[cb renderCommandEncoderWithDescriptor:pass];CHECK(render);[render setRenderPipelineState:state];
  for(unsigned draw=0;draw<DRAWS;draw++)[render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[render endEncoding];CHECK(finish(cb));
 }}
 uint64_t elapsed=now()-start,after=copied(frontend);id<MTLBuffer> output=[device newBufferWithLength:row*H options:MTLResourceStorageModeShared];CHECK(output);id<MTLCommandBuffer> cb=[queue commandBuffer];id<MTLBlitCommandEncoder> blit=[cb blitCommandEncoder];[blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(W,H,1) toBuffer:output destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:row*H];[blit endEncoding];CHECK(finish(cb));
 unsigned matched=0;const uint8_t *pixels=output.contents;for(unsigned p=0;p<W*H;p++){const uint8_t *v=pixels+4*p;if(v[0]==192&&v[1]==128&&v[2]==64&&v[3]==255)matched++;}
 printf("fetch pixels=%u/%u draws_per_frame=%u frames=%u frame_us=%.2f fps=%.2f",matched,W*H,DRAWS,FRAMES,(double)elapsed/1000/FRAMES,1e9*FRAMES/elapsed);
 if(bytes!=UINT64_MAX&&after!=UINT64_MAX){printf(" feedback_copy_bytes=%llu",after-bytes);if(!baseline)CHECK(after==bytes);}
 printf(" first_BGRA=%u,%u,%u,%u\n",pixels[0],pixels[1],pixels[2],pixels[3]);CHECK(matched==W*H);
 // Fetch -> ordinary write -> fetch in the same pass, covering the read-before-write dependency.
 pipeline.fragmentFunction=[library newFunctionWithName:@"fetch_reset"];
 id<MTLRenderPipelineState> reset=[device newRenderPipelineStateWithDescriptor:pipeline error:&error];CHECK(reset);
 MTLRenderPassDescriptor *mixed=[MTLRenderPassDescriptor renderPassDescriptor];mixed.colorAttachments[0].texture=texture;mixed.colorAttachments[0].loadAction=MTLLoadActionClear;mixed.colorAttachments[0].storeAction=MTLStoreActionStore;mixed.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
 cb=[queue commandBuffer];id<MTLRenderCommandEncoder> render=[cb renderCommandEncoderWithDescriptor:mixed];CHECK(render);
 [render setRenderPipelineState:state];for(unsigned i=0;i<64;i++)[render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
 [render setRenderPipelineState:reset];[render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
 [render setRenderPipelineState:state];for(unsigned i=0;i<32;i++)[render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[render endEncoding];
 blit=[cb blitCommandEncoder];[blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(W,H,1) toBuffer:output destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:row*H];[blit endEncoding];CHECK(finish(cb));
 pixels=output.contents;matched=0;for(unsigned p=0;p<W*H;p++){const uint8_t *v=pixels+4*p;if(v[0]==96&&v[1]==64&&v[2]==32&&v[3]==255)matched++;}printf("mixed fetch/write/fetch pixels=%u/%u\n",matched,W*H);CHECK(matched==W*H);
 // Signed attachment reads preserve negative values, rather than using an unsigned image type.
 d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Sint width:32 height:32 mipmapped:NO];d.usage=MTLTextureUsageRenderTarget;d.storageMode=MTLStorageModePrivate;
 id<MTLTexture> signedTexture=[device newTextureWithDescriptor:d];CHECK(signedTexture);
 pipeline.fragmentFunction=[library newFunctionWithName:@"fetch_signed"];pipeline.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA32Sint;
 id<MTLRenderPipelineState> signedState=[device newRenderPipelineStateWithDescriptor:pipeline error:&error];CHECK(signedState);
 id<MTLBuffer> signedOutput=[device newBufferWithLength:32*32*16 options:MTLResourceStorageModeShared];CHECK(signedOutput);
 mixed.colorAttachments[0].texture=signedTexture;mixed.colorAttachments[0].clearColor=MTLClearColorMake(-5,-10,-15,1);
 cb=[queue commandBuffer];render=[cb renderCommandEncoderWithDescriptor:mixed];CHECK(render);[render setRenderPipelineState:signedState];for(unsigned i=0;i<2;i++)[render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[render endEncoding];
 blit=[cb blitCommandEncoder];[blit copyFromTexture:signedTexture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(32,32,1) toBuffer:signedOutput destinationOffset:0 destinationBytesPerRow:512 destinationBytesPerImage:16384];[blit endEncoding];CHECK(finish(cb));
 const int32_t *words=signedOutput.contents;matched=0;for(unsigned p=0;p<1024;p++)if(words[4*p]==-3&&words[4*p+1]==-6&&words[4*p+2]==-9&&words[4*p+3]==1)matched++;
 printf("signed fetch pixels=%u/1024 first=%d,%d,%d,%d\n",matched,words[0],words[1],words[2],words[3]);CHECK(matched==1024);
 // More live target views than the cache cap, all recorded in one command buffer.
 @autoreleasepool {
 enum{TARGETS=145};NSMutableArray<id<MTLTexture>> *targets=[NSMutableArray new];
 id<MTLBuffer> stressOutput=[device newBufferWithLength:TARGETS*4096 options:MTLResourceStorageModeShared];CHECK(stressOutput);
 d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:32 height:32 mipmapped:NO];d.usage=MTLTextureUsageRenderTarget;d.storageMode=MTLStorageModePrivate;
 cb=[queue commandBuffer];
 for(unsigned i=0;i<TARGETS;i++){@autoreleasepool{
  id<MTLTexture> small=[device newTextureWithDescriptor:d];CHECK(small);[targets addObject:small];
  mixed.colorAttachments[0].texture=small;mixed.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
  render=[cb renderCommandEncoderWithDescriptor:mixed];CHECK(render);[render setRenderPipelineState:state];[render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[render endEncoding];
  blit=[cb blitCommandEncoder];[blit copyFromTexture:small sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(32,32,1) toBuffer:stressOutput destinationOffset:i*4096 destinationBytesPerRow:128 destinationBytesPerImage:4096];[blit endEncoding];
 }}
 CHECK(finish(cb));const uint8_t *stress=stressOutput.contents;matched=0;
 for(unsigned p=0;p<TARGETS*1024;p++)if(stress[4*p]==3&&stress[4*p+1]==2&&stress[4*p+2]==1&&stress[4*p+3]==255)matched++;
 printf("retained framebuffer stress pixels=%u/%u\n",matched,TARGETS*1024);CHECK(matched==TARGETS*1024);
 unsigned long long live[3]={};if(livePasses(frontend,live)){
  for(unsigned i=0;(live[0]>128||live[1]>128||live[2]>8)&&i<200;i++){usleep(10000);CHECK(livePasses(frontend,live));}
  printf("native pass live after stress=%llu/%llu/%llu\n",live[0],live[1],live[2]);
  CHECK(live[0]>0&&live[0]<=128&&live[1]==128&&live[2]<=8);
 }
 mixed.colorAttachments[0].texture=nil;[targets removeAllObjects];render=nil;blit=nil;cb=nil;
 }
 unsigned long long live[3]={};
 void(*relieve)(void)=frontend?dlsym(frontend,"native_bridge_metal_relieve_memory"):NULL;if(relieve)relieve();
 if(livePasses(frontend,live)){
  for(unsigned i=0;(live[0]||live[1]||live[2]>8)&&i<200;i++){usleep(10000);CHECK(livePasses(frontend,live));}
  printf("native pass live after releasing stress=%llu/%llu/%llu\n",live[0],live[1],live[2]);CHECK(live[0]==0&&live[1]==0&&live[2]<=8);
 }
 puts("framebuffer fetch checks passed");return 0;
}}
