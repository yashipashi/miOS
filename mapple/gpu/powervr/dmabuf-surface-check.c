// SPDX-License-Identifier: GPL-3.0-or-later
// Independent GPU read/write check of the kernel IOSurface descriptor import.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <IOSurface/IOSurfaceRef.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include "../../../kernel/mediatek/common/gpu/pvr/xnu/pvr_xnu_uapi.h"
extern void sys_dcache_flush(void *,size_t);
#define CHECK(x) do { VkResult r=(x);printf("%s: %d\n",#x,r);fflush(stdout);if(r!=VK_SUCCESS)return 10; }while(0)
#define LOAD(name) PFN_##name name=(PFN_##name)get(instance,#name)
static void num(CFMutableDictionaryRef d,CFStringRef key,int value){CFNumberRef n=CFNumberCreate(NULL,kCFNumberIntType,&value);CFDictionarySetValue(d,key,n);CFRelease(n);}
struct delayed_gate { int timeline; int error; };
static void *release_gate(void *arg){
 struct delayed_gate *gate=arg;
 usleep(250000); // Release within IOSurface's one-second CPU wait budget, even on assertion failure.
 struct pvr_xnu_sw_timeline_advance progress={0};
 gate->error=ioctl(gate->timeline,PVR_XNU_SW_SYNC_IOC_INC,&progress);
 return NULL;
}
int main(int argc,char **argv){
 if(argc!=2)return 1;
 CFMutableDictionaryRef dict=CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
 num(dict,kIOSurfaceWidth,64);num(dict,kIOSurfaceHeight,32);num(dict,kIOSurfaceBytesPerElement,4);num(dict,kIOSurfacePixelFormat,0x42475241);
 IOSurfaceRef surface=IOSurfaceCreate(dict);CFRelease(dict);if(!surface)return 2;
 size_t size=IOSurfaceGetAllocSize(surface);void *base=IOSurfaceGetBaseAddress(surface);
 if(IOSurfaceLock(surface,0,NULL))return 2;memset(base,0xA7,size);IOSurfaceUnlock(surface,0,NULL);sys_dcache_flush(base,size);
 int render=open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC);
 struct mapple_pvr_iosurface_fd exported={IOSurfaceGetID(surface),0,-1,0};
 if(render<0||ioctl(render,MAPPLE_PVR_IOSURFACE_FD,&exported)){perror("surface fd");return 2;}close(render);
 void *dso=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);if(!dso){fprintf(stderr,"%s\n",dlerror());return 2;}
 PFN_vkGetInstanceProcAddr get=dlsym(dso,"vkGetInstanceProcAddr");
 PFN_vkCreateInstance create=(PFN_vkCreateInstance)get(NULL,"vkCreateInstance");
 VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_1};
 VkInstanceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};VkInstance instance;CHECK(create(&ci,NULL,&instance));
 LOAD(vkEnumeratePhysicalDevices);uint32_t count=1;VkPhysicalDevice p;CHECK(vkEnumeratePhysicalDevices(instance,&count,&p));
 LOAD(vkGetPhysicalDeviceQueueFamilyProperties);uint32_t n=0;vkGetPhysicalDeviceQueueFamilyProperties(p,&n,NULL);VkQueueFamilyProperties *families=calloc(n,sizeof *families);vkGetPhysicalDeviceQueueFamilyProperties(p,&n,families);uint32_t family=0;while(family<n&&!(families[family].queueFlags&VK_QUEUE_GRAPHICS_BIT))family++;free(families);if(family==n)return 3;
 LOAD(vkGetPhysicalDeviceExternalSemaphoreProperties);
 VkPhysicalDeviceExternalSemaphoreInfo semquery={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,.handleType=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
 VkExternalSemaphoreProperties semprops={.sType=VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
 vkGetPhysicalDeviceExternalSemaphoreProperties(p,&semquery,&semprops);
 printf("Native semaphore import features=%#x\n",semprops.externalSemaphoreFeatures);
 if(!(semprops.externalSemaphoreFeatures&VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT))return 3;
 const char *extensions[]={"VK_KHR_external_memory_fd","VK_EXT_external_memory_dma_buf","VK_KHR_buffer_device_address","VK_KHR_external_semaphore_fd"};float priority=1;
 VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&priority};
 VkPhysicalDeviceBufferDeviceAddressFeatures bda={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES,.bufferDeviceAddress=1};
 VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.pNext=&bda,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi,.enabledExtensionCount=4,.ppEnabledExtensionNames=extensions};
 LOAD(vkCreateDevice);VkDevice device;CHECK(vkCreateDevice(p,&di,NULL,&device));
 LOAD(vkGetDeviceProcAddr);
#define DEV(name) PFN_##name name=(PFN_##name)vkGetDeviceProcAddr(device,#name)
 DEV(vkCreateBuffer);DEV(vkGetBufferMemoryRequirements);DEV(vkGetMemoryFdPropertiesKHR);DEV(vkAllocateMemory);DEV(vkBindBufferMemory);
 VkExternalMemoryBufferCreateInfo external={.sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,.handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
 VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.pNext=&external,.size=size,.usage=0x201ff,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};VkBuffer buffer;CHECK(vkCreateBuffer(device,&bi,NULL,&buffer));
 VkMemoryRequirements needs;vkGetBufferMemoryRequirements(device,buffer,&needs);
 VkMemoryFdPropertiesKHR fdprops={.sType=VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};CHECK(vkGetMemoryFdPropertiesKHR(device,VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,exported.fd,&fdprops));
 printf("fd types=%#x buffer types=%#x needs=%llu allocation=%zu\n",fdprops.memoryTypeBits,needs.memoryTypeBits,(unsigned long long)needs.size,size);fflush(stdout);
 LOAD(vkGetPhysicalDeviceMemoryProperties);VkPhysicalDeviceMemoryProperties memory;vkGetPhysicalDeviceMemoryProperties(p,&memory);uint32_t type=0;
 while(type<memory.memoryTypeCount && (!((1u<<type)&fdprops.memoryTypeBits&needs.memoryTypeBits) || (memory.memoryTypes[type].propertyFlags&6)!=6))type++;
 if(type==memory.memoryTypeCount||needs.size>size)return 4;
 VkImportMemoryFdInfoKHR imp={.sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,.handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,.fd=exported.fd};
 VkMemoryAllocateFlagsInfo flags={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,.pNext=&imp,.flags=VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
 VkMemoryAllocateInfo allocation={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.pNext=&flags,.allocationSize=size,.memoryTypeIndex=type};VkDeviceMemory mem;CHECK(vkAllocateMemory(device,&allocation,NULL,&mem));
 CHECK(vkBindBufferMemory(device,buffer,mem,0));
 VkBufferCreateInfo readinfo={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=size,.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};VkBuffer readbuffer;CHECK(vkCreateBuffer(device,&readinfo,NULL,&readbuffer));
 VkMemoryRequirements readneeds;vkGetBufferMemoryRequirements(device,readbuffer,&readneeds);uint32_t readtype=0;while(readtype<memory.memoryTypeCount && (!((1u<<readtype)&readneeds.memoryTypeBits) || (memory.memoryTypes[readtype].propertyFlags&6)!=6))readtype++;if(readtype==memory.memoryTypeCount)return 4;
 VkMemoryAllocateInfo readalloc={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=readneeds.size,.memoryTypeIndex=readtype};VkDeviceMemory readmem;CHECK(vkAllocateMemory(device,&readalloc,NULL,&readmem));CHECK(vkBindBufferMemory(device,readbuffer,readmem,0));DEV(vkMapMemory);void *readbytes;CHECK(vkMapMemory(device,readmem,0,size,0,&readbytes));memset(readbytes,0,size);
 DEV(vkGetFenceStatus);DEV(vkCreateSemaphore);DEV(vkImportSemaphoreFdKHR);
 int timeline=open("/dev/pvr_sync",O_RDWR|O_CLOEXEC);
 struct pvr_xnu_sw_create_fence point={.fence=-1};
 if(timeline<0||ioctl(timeline,PVR_XNU_SYNC_IOC_FORCE_SW_ONLY)||ioctl(timeline,PVR_XNU_SW_SYNC_IOC_CREATE_FENCE,&point)){perror("native gate");return 7;}
 VkSemaphoreCreateInfo seminfo={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};VkSemaphore gate;
 CHECK(vkCreateSemaphore(device,&seminfo,NULL,&gate));
 VkImportSemaphoreFdInfoKHR semimport={.sType=VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,.semaphore=gate,.flags=VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,.handleType=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,.fd=point.fence};
 CHECK(vkImportSemaphoreFdKHR(device,&semimport));
 DEV(vkCreateCommandPool);DEV(vkAllocateCommandBuffers);DEV(vkBeginCommandBuffer);DEV(vkCmdFillBuffer);DEV(vkEndCommandBuffer);DEV(vkCreateFence);DEV(vkGetDeviceQueue);DEV(vkQueueSubmit);DEV(vkWaitForFences);
 VkCommandPoolCreateInfo poolinfo={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family};VkCommandPool pool;CHECK(vkCreateCommandPool(device,&poolinfo,NULL,&pool));
 VkCommandBufferAllocateInfo cbinfo={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};VkCommandBuffer cmd;CHECK(vkAllocateCommandBuffers(device,&cbinfo,&cmd));VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};CHECK(vkBeginCommandBuffer(cmd,&begin));
 DEV(vkCmdCopyBuffer);DEV(vkCmdPipelineBarrier);VkBufferCopy copy={.size=size};vkCmdCopyBuffer(cmd,buffer,readbuffer,1,&copy);
 VkBufferMemoryBarrier barrier={.sType=VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT,.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.buffer=buffer,.size=size};vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,1,&barrier,0,NULL);
 vkCmdFillBuffer(cmd,buffer,0,size,0x12345678);CHECK(vkEndCommandBuffer(cmd));
 VkFenceCreateInfo fenceinfo={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VkFence fence;CHECK(vkCreateFence(device,&fenceinfo,NULL,&fence));VkQueue queue;vkGetDeviceQueue(device,family,0,&queue);VkPipelineStageFlags waitstage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.waitSemaphoreCount=1,.pWaitSemaphores=&gate,.pWaitDstStageMask=&waitstage,.commandBufferCount=1,.pCommandBuffers=&cmd};
 int producer=open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC);
 struct mapple_pvr_surface_begin promise={.count=1,.ids={IOSurfaceGetID(surface)}};
 if(producer<0||ioctl(producer,MAPPLE_PVR_SURFACE_BEGIN,&promise)){perror("surface begin");return 7;}
 kern_return_t before=IOSurfaceLock(surface,kIOSurfaceLockReadOnly|kIOSurfaceLockAvoidSync,NULL);
 if(before==0){IOSurfaceUnlock(surface,kIOSurfaceLockReadOnly,NULL);fputs("Unsubmitted promise failed to block CPU access\n",stderr);return 7;}
 struct delayed_gate delayed={.timeline=timeline};pthread_t releaser;
 if(pthread_create(&releaser,NULL,release_gate,&delayed))return 7;
 VkResult submitted=vkQueueSubmit(queue,1,&submit,fence);printf("vkQueueSubmit: %d\n",submitted);fflush(stdout);
 if(submitted!=VK_SUCCESS){pthread_join(releaser,NULL);return 10;}
 if(ioctl(producer,MAPPLE_PVR_SURFACE_SEAL)){perror("surface seal");pthread_join(releaser,NULL);return 7;}close(producer);
 kern_return_t pending=IOSurfaceLock(surface,kIOSurfaceLockReadOnly|kIOSurfaceLockAvoidSync,NULL);
 if(pending==0){
  IOSurfaceUnlock(surface,kIOSurfaceLockReadOnly,NULL);
  printf("Unexpected idle: Vulkan fence=%d (NOT_READY=%d)\n",vkGetFenceStatus(device,fence),VK_NOT_READY);fflush(stdout);
  pthread_join(releaser,NULL);CHECK(vkWaitForFences(device,1,&fence,VK_TRUE,8000000000ull));
  fputs("Pending hardware checkpoint failed to block CPU access\n",stderr);return 7;
 }
 puts("IOSurface promise and pending hardware checkpoint both block CPU access");fflush(stdout);
 if(vkGetFenceStatus(device,fence)!=VK_NOT_READY){pthread_join(releaser,NULL);fputs("Native gate did not hold the Vulkan submission\n",stderr);return 7;}
 kern_return_t waited=IOSurfaceLock(surface,kIOSurfaceLockReadOnly,NULL);
 if(!waited)IOSurfaceUnlock(surface,kIOSurfaceLockReadOnly,NULL);
 pthread_join(releaser,NULL);close(timeline);if(delayed.error)return 7;
 if(waited){fputs("IOSurface hardware completion wait failed\n",stderr);return 7;}
 puts("IOSurface CPU lock waited for hardware; no Vulkan fence wait used");

 sys_dcache_flush(readbytes,size);uint32_t *readwords=readbytes;unsigned readbad=0;for(size_t i=0;i<size/4;i++)if(readwords[i]!=0xA7A7A7A7)readbad++;printf("IOSurface DMA read: %zu/%zu words match\n",size/4-readbad,size/4);
 sys_dcache_flush(base,size);if(IOSurfaceLock(surface,kIOSurfaceLockReadOnly,NULL))return 5;uint32_t *words=base;unsigned bad=0;for(size_t i=0;i<size/4;i++)if(words[i]!=0x12345678)bad++;IOSurfaceUnlock(surface,kIOSurfaceLockReadOnly,NULL);printf("IOSurface DMA import: %zu/%zu words match\n",size/4-bad,size/4);fflush(stdout);
 DEV(vkDestroySemaphore);DEV(vkDestroyFence);DEV(vkDestroyCommandPool);DEV(vkDestroyBuffer);DEV(vkFreeMemory);DEV(vkDestroyDevice);vkDestroySemaphore(device,gate,NULL);vkDestroyFence(device,fence,NULL);vkDestroyCommandPool(device,pool,NULL);vkDestroyBuffer(device,buffer,NULL);vkFreeMemory(device,mem,NULL);DEV(vkUnmapMemory);vkUnmapMemory(device,readmem);vkDestroyBuffer(device,readbuffer,NULL);vkFreeMemory(device,readmem,NULL);vkDestroyDevice(device,NULL);LOAD(vkDestroyInstance);vkDestroyInstance(instance,NULL);CFRelease(surface);return (bad||readbad)?6:0;
}
