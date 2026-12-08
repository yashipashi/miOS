// SPDX-License-Identifier: MIT
// Owned regression: whole clears skip old contents, partial clears and prior reads preserve them.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"clear upload check failed at %d: %s\n",__LINE__,#x);return 1;}}while(0)
enum {W=96,H=64,Row=448};
static BOOL finish(id<MTLCommandBuffer> cb){
 dispatch_semaphore_t done=dispatch_semaphore_create(0);
 [cb addCompletedHandler:^(id<MTLCommandBuffer> result){(void)result;dispatch_semaphore_signal(done);}];
 [cb commit];return !dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,8*NSEC_PER_SEC))&&cb.status==MTLCommandBufferStatusCompleted;
}
static void readTexture(id<MTLCommandBuffer> cb,id<MTLTexture> texture,id<MTLBuffer> output){
 id<MTLBlitCommandEncoder> blit=[cb blitCommandEncoder];
 [blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(W,H,1) toBuffer:output destinationOffset:0 destinationBytesPerRow:Row destinationBytesPerImage:Row*H];[blit endEncoding];
}
static uint64_t copies(void *library){
 size_t (*report)(char*,size_t)=library?dlsym(library,"native_bridge_metal_telemetry"):NULL;if(!report)return UINT64_MAX;
 char text[32768]={0};report(text,sizeof text);const char *at=strstr(text,"import-copy ");unsigned long long count=0;
 return at&&sscanf(at,"import-copy %llu",&count)==1?count:UINT64_MAX;
}
static BOOL pixel(const uint8_t *p,BOOL red){return p[0]==(red?0:255)&&p[1]==0&&p[2]==(red?255:0)&&p[3]==255;}
int main(int argc,char **argv){@autoreleasepool{
 CHECK(argc==1||argc==4||argc==5);void *library=NULL;id<MTLDevice> device=nil;
 if(argc>=4){library=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);id(*open)(const char*,const char*,uint64_t,void(*)(const char*,const char*))=library?dlsym(library,"native_bridge_metal_open"):NULL;CHECK(open);device=open(argv[2],argv[3],0,NULL);}else device=MTLCreateSystemDefaultDevice();
 CHECK(device);printf("clear upload device: %s\n",device.name.UTF8String);
 NSDictionary *properties=@{(__bridge NSString*)kIOSurfaceWidth:@(W),(__bridge NSString*)kIOSurfaceHeight:@(H),(__bridge NSString*)kIOSurfaceBytesPerElement:@4,(__bridge NSString*)kIOSurfaceBytesPerRow:@(Row),(__bridge NSString*)kIOSurfacePixelFormat:@(0x42475241)};
 IOSurfaceRef surface=IOSurfaceCreate((__bridge CFDictionaryRef)properties);CHECK(surface&&IOSurfaceGetBytesPerRow(surface)==Row);
 MTLTextureDescriptor *d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO];d.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;d.storageMode=MTLStorageModeShared;
 id<MTLTexture> a=[device newTextureWithDescriptor:d iosurface:surface plane:0],b=[device newTextureWithDescriptor:d iosurface:surface plane:0];CHECK(a&&b&&a!=b);
 id<MTLCommandQueue> queue=[device newCommandQueue];CHECK(queue);
 for(unsigned phase=0;phase<4;phase++){@autoreleasepool{
  CHECK(!IOSurfaceLock(surface,0,NULL));uint8_t *raw=IOSurfaceGetBaseAddress(surface);memset(raw,0x5a,Row*H);
  for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++){uint8_t *p=raw+y*Row+x*4;p[0]=255;p[1]=0;p[2]=0;p[3]=255;}
  CHECK(!IOSurfaceUnlock(surface,0,NULL));
  id<MTLBuffer> output=[device newBufferWithLength:Row*H options:MTLResourceStorageModeShared];id<MTLBuffer> before=[device newBufferWithLength:Row*H options:MTLResourceStorageModeShared];CHECK(output&&before);
  uint64_t start=copies(library);id<MTLCommandBuffer> cb=[queue commandBuffer];
  if(phase==1)readTexture(cb,b,before);
  MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.colorAttachments[0].texture=b;pass.colorAttachments[0].loadAction=phase==3?MTLLoadActionLoad:MTLLoadActionClear;pass.colorAttachments[0].storeAction=MTLStoreActionStore;pass.colorAttachments[0].clearColor=MTLClearColorMake(1,0,0,1);
  if(phase==2){pass.renderTargetWidth=32;pass.renderTargetHeight=32;}
  id<MTLRenderCommandEncoder> render=[cb renderCommandEncoderWithDescriptor:pass];CHECK(render);[render endEncoding];readTexture(cb,a,output);CHECK(finish(cb));
  const uint8_t *got=output.contents,*prior=before.contents;
  for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++){BOOL red=phase!=3&&(phase!=2||(x<32&&y<32));CHECK(pixel(got+y*Row+x*4,red));if(phase==1)CHECK(pixel(prior+y*Row+x*4,NO));}
  CHECK(!IOSurfaceLock(surface,kIOSurfaceLockReadOnly,NULL));raw=IOSurfaceGetBaseAddress(surface);
  for(unsigned y=0;y<H;y++){for(unsigned x=0;x<W;x++){BOOL red=phase!=3&&(phase!=2||(x<32&&y<32));CHECK(pixel(raw+y*Row+x*4,red));}for(unsigned x=W*4;x<Row;x++)CHECK(raw[y*Row+x]==0x5a);}
  CHECK(!IOSurfaceUnlock(surface,kIOSurfaceLockReadOnly,NULL));
  uint64_t end=copies(library);const char *name=phase==0?"whole clear, alias read":phase==1?"prior read, then whole clear":phase==2?"partial clear preserves outside":"load preserves CPU update";
  printf("%s:6144/6144 pixels,4096/4096 padding bytes",name);
  if(start!=UINT64_MAX&&end!=UINT64_MAX){printf("; imported image copies=%llu",end-start);if(argc==4)CHECK(end-start==(phase==0?2:3));}
  puts("");
 }}
 CFRelease(surface);puts("clear upload checks passed");return 0;
}}
