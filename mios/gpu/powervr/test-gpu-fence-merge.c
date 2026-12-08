// Authored regression: pending GPU SYNC_FD imported by a second Vulkan device.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "pvr_xnu_uapi.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
#define FUNCTIONS(X) X(GetDeviceQueue) X(CreateSemaphore) X(GetSemaphoreFdKHR) X(ImportSemaphoreFdKHR) X(QueueSubmit) X(CreateFence) X(GetFenceStatus) X(WaitForFences) X(CreateBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) X(BindBufferMemory) X(MapMemory) X(InvalidateMappedMemoryRanges) X(CreateCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdFillBuffer) X(CmdPipelineBarrier) X(DestroyDevice) X(DestroyBuffer) X(FreeMemory) X(DestroySemaphore) X(DestroyFence) X(DestroyCommandPool) X(UnmapMemory)
#define DECL(N) PFN_vk##N N;
struct device { VkDevice d; VkQueue q; FUNCTIONS(DECL) };
#undef DECL
static int timeline=-1;
static atomic_int advanced;
static int advance(void) {
 if(atomic_exchange(&advanced,1))return 0;
 struct pvr_xnu_sw_timeline_advance a={0};
 int result=ioctl(timeline,PVR_XNU_SW_SYNC_IOC_INC,&a);
 printf("software gate advance result=%d point=%llu\n",result,(unsigned long long)a.sync_pt_idx);fflush(stdout);return result;
}
static void *watchdog(void *unused) {
 (void)unused;
 for(unsigned n=0;n<60&&!atomic_load(&advanced);n++)usleep(50000);
 if(!atomic_load(&advanced)){puts("watchdog released software gate");advance();}
 return NULL;
}
#define OK(call) do { VkResult r=(call); if(r!=VK_SUCCESS){fprintf(stderr,"%s -> %d\n",#call,r);if(timeline>=0)advance();return 10;} } while(0)
#define CHECK(x) do { if(!(x)){fprintf(stderr,"check failed: %s\n",#x);if(timeline>=0)advance();return 11;} } while(0)
int main(int argc,char **argv) {
 CHECK(argc==2||argc==3);void *lib=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);if(!lib)fprintf(stderr,"dlopen: %s\n",dlerror());CHECK(lib);
 PFN_vkGetInstanceProcAddr gi=(PFN_vkGetInstanceProcAddr)dlsym(lib,"vkGetInstanceProcAddr");CHECK(gi);
 PFN_vkCreateInstance create=(PFN_vkCreateInstance)gi(NULL,"vkCreateInstance");CHECK(create);
 VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.pApplicationName="owned cross-device fence",.apiVersion=VK_API_VERSION_1_1};
 VkInstanceCreateInfo ii={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};VkInstance instance;OK(create(&ii,NULL,&instance));
 #define I(N) PFN_vk##N N=(PFN_vk##N)gi(instance,"vk"#N);CHECK(N)
 I(EnumeratePhysicalDevices);I(GetPhysicalDeviceQueueFamilyProperties);I(GetPhysicalDeviceMemoryProperties);I(GetPhysicalDeviceExternalSemaphoreProperties);I(CreateDevice);I(GetDeviceProcAddr);I(DestroyInstance);
 uint32_t count=1;VkPhysicalDevice gpu;OK(EnumeratePhysicalDevices(instance,&count,&gpu));CHECK(count);
 VkPhysicalDeviceExternalSemaphoreInfo si={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,.handleType=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
 VkExternalSemaphoreProperties props={.sType=VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};GetPhysicalDeviceExternalSemaphoreProperties(gpu,&si,&props);
 CHECK((props.externalSemaphoreFeatures&(VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT))==(VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT));
 uint32_t nq=0;GetPhysicalDeviceQueueFamilyProperties(gpu,&nq,NULL);CHECK(nq&&nq<128);VkQueueFamilyProperties queues[128];GetPhysicalDeviceQueueFamilyProperties(gpu,&nq,queues);
 uint32_t family=0;while(family<nq&&!(queues[family].queueFlags&VK_QUEUE_GRAPHICS_BIT))family++;CHECK(family<nq);
 float priority=1;VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&priority};
 const char *extensions[]={VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME};VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi,.enabledExtensionCount=1,.ppEnabledExtensionNames=extensions};
 unsigned Producers=argc==3?(unsigned)strtoul(argv[2],NULL,10):33;CHECK(Producers>0&&Producers<=64);
 struct device a={0},b={0};struct device *all[]={&a,&b};
 for(unsigned j=0;j<2;j++){struct device *c=all[j];OK(CreateDevice(gpu,&di,NULL,&c->d));
 #define LOAD(N) c->N=(PFN_vk##N)GetDeviceProcAddr(c->d,"vk"#N);CHECK(c->N);
 FUNCTIONS(LOAD)
 #undef LOAD
 c->GetDeviceQueue(c->d,family,0,&c->q);}
 VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=4096,.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};VkBuffer buffer;OK(b.CreateBuffer(b.d,&bi,NULL,&buffer));
 VkMemoryRequirements req;b.GetBufferMemoryRequirements(b.d,buffer,&req);VkPhysicalDeviceMemoryProperties memory;GetPhysicalDeviceMemoryProperties(gpu,&memory);
 uint32_t mt=0;while(mt<memory.memoryTypeCount&&(!(req.memoryTypeBits&(1u<<mt))||!(memory.memoryTypes[mt].propertyFlags&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)))mt++;CHECK(mt<memory.memoryTypeCount);
 VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=req.size,.memoryTypeIndex=mt};VkDeviceMemory allocation;OK(b.AllocateMemory(b.d,&ai,NULL,&allocation));OK(b.BindBufferMemory(b.d,buffer,allocation,0));void *bytes;OK(b.MapMemory(b.d,allocation,0,VK_WHOLE_SIZE,0,&bytes));
 VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family};VkCommandPool pool;OK(b.CreateCommandPool(b.d,&pi,NULL,&pool));VkCommandBufferAllocateInfo ci={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};VkCommandBuffer command;OK(b.AllocateCommandBuffers(b.d,&ci,&command));VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};OK(b.BeginCommandBuffer(command,&begin));b.CmdFillBuffer(command,buffer,0,4096,0x1234face);
 VkMemoryBarrier barrier={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.dstAccessMask=VK_ACCESS_HOST_READ_BIT};b.CmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&barrier,0,NULL,0,NULL);OK(b.EndCommandBuffer(command));
 VkBufferCreateInfo pbi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=4096,.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};VkBuffer pbuffer;OK(a.CreateBuffer(a.d,&pbi,NULL,&pbuffer));
 VkMemoryRequirements preq;a.GetBufferMemoryRequirements(a.d,pbuffer,&preq);VkPhysicalDeviceMemoryProperties pmemory;GetPhysicalDeviceMemoryProperties(gpu,&pmemory);
 uint32_t pmt=0;while(pmt<pmemory.memoryTypeCount&&(!(preq.memoryTypeBits&(1u<<pmt))||!(pmemory.memoryTypes[pmt].propertyFlags&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)))pmt++;CHECK(pmt<pmemory.memoryTypeCount);
 VkMemoryAllocateInfo pai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=preq.size,.memoryTypeIndex=pmt};VkDeviceMemory pallocation;OK(a.AllocateMemory(a.d,&pai,NULL,&pallocation));OK(a.BindBufferMemory(a.d,pbuffer,pallocation,0));void *pbytes;OK(a.MapMemory(a.d,pallocation,0,VK_WHOLE_SIZE,0,&pbytes));
 VkCommandPoolCreateInfo ppi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family};VkCommandPool ppool;OK(a.CreateCommandPool(a.d,&ppi,NULL,&ppool));VkCommandBufferAllocateInfo pci={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=ppool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};VkCommandBuffer pcommand;OK(a.AllocateCommandBuffers(a.d,&pci,&pcommand));VkCommandBufferBeginInfo pbegin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT};OK(a.BeginCommandBuffer(pcommand,&pbegin));a.CmdFillBuffer(pcommand,pbuffer,0,4096,0x1234face);
 VkMemoryBarrier pbarrier={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.dstAccessMask=VK_ACCESS_HOST_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT};a.CmdPipelineBarrier(pcommand,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&pbarrier,0,NULL,0,NULL);OK(a.EndCommandBuffer(pcommand));
 VkSemaphoreCreateInfo plain={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};VkSemaphore gate[Producers],output[Producers],input;OK(b.CreateSemaphore(b.d,&plain,NULL,&input));VkExportSemaphoreCreateInfo export={.sType=VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,.handleTypes=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};VkSemaphoreCreateInfo exporting={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,.pNext=&export};
 timeline=open("/dev/pvr_sync",O_RDWR|O_CLOEXEC);CHECK(timeline>=0);CHECK(ioctl(timeline,PVR_XNU_SYNC_IOC_FORCE_SW_ONLY,NULL)==0);struct pvr_xnu_sw_create_fence point={.fence=-1};CHECK(ioctl(timeline,PVR_XNU_SW_SYNC_IOC_CREATE_FENCE,&point)==0);
 pthread_t timer;CHECK(pthread_create(&timer,NULL,watchdog,NULL)==0);
 VkImportSemaphoreFdInfoKHR import={.sType=VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,.flags=VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,.handleType=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
 VkPipelineStageFlags stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;int fd=-1;
 for(unsigned n=0;n<Producers;n++) {
  OK(a.CreateSemaphore(a.d,&plain,NULL,&gate[n]));OK(a.CreateSemaphore(a.d,&exporting,NULL,&output[n]));
  import.semaphore=gate[n];import.fd=dup(point.fence);CHECK(import.fd>=0);OK(a.ImportSemaphoreFdKHR(a.d,&import));
  VkSubmitInfo producer={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.waitSemaphoreCount=1,.pWaitSemaphores=&gate[n],.pWaitDstStageMask=&stage,.commandBufferCount=1,.pCommandBuffers=&pcommand,.signalSemaphoreCount=1,.pSignalSemaphores=&output[n]};OK(a.QueueSubmit(a.q,1,&producer,VK_NULL_HANDLE));
  VkSemaphoreGetFdInfoKHR get={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,.semaphore=output[n],.handleType=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};int next=-1;OK(a.GetSemaphoreFdKHR(a.d,&get,&next));CHECK(next>=0);
  struct pollfd poller={.fd=next,.events=POLLIN};CHECK(poll(&poller,1,0)==0);
  if(fd<0)fd=next;
  else {
   struct merge_data {char name[32];int32_t fd2,fence;uint32_t flags,pad;} merge={.name="owned33pending",.fd2=next,.fence=-1};
   CHECK(ioctl(fd,_IOWR('>',3,struct merge_data),&merge)==0);close(fd);close(next);fd=merge.fence;
  }
 }
 close(point.fence);printf("merged %u pending hardware fences behind software gate\n",Producers);fflush(stdout);
 import.semaphore=input;import.fd=fd;OK(b.ImportSemaphoreFdKHR(b.d,&import));VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VkFence finished;OK(b.CreateFence(b.d,&fi,NULL,&finished));VkSubmitInfo consumer={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.waitSemaphoreCount=1,.pWaitSemaphores=&input,.pWaitDstStageMask=&stage,.commandBufferCount=1,.pCommandBuffers=&command};OK(b.QueueSubmit(b.q,1,&consumer,finished));usleep(200000);CHECK(!atomic_load(&advanced));CHECK(b.GetFenceStatus(b.d,finished)==VK_NOT_READY);puts("second device remains blocked on the pending hardware fence");CHECK(advance()==0);pthread_join(timer,NULL);
 OK(b.WaitForFences(b.d,1,&finished,VK_TRUE,5000000000ull));VkMappedMemoryRange range={.sType=VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,.memory=allocation,.offset=0,.size=VK_WHOLE_SIZE};OK(b.InvalidateMappedMemoryRanges(b.d,1,&range));unsigned matched=0;for(unsigned n=0;n<1024;n++)matched+=((const uint32_t*)bytes)[n]==0x1234face;printf("cross-device GPU fence: %u/1024 words after real producer completion\n",matched);CHECK(matched==1024);
 close(timeline);timeline=-1;a.DestroyCommandPool(a.d,ppool,NULL);a.UnmapMemory(a.d,pallocation);a.DestroyBuffer(a.d,pbuffer,NULL);a.FreeMemory(a.d,pallocation,NULL);b.DestroyFence(b.d,finished,NULL);b.DestroyCommandPool(b.d,pool,NULL);b.UnmapMemory(b.d,allocation);b.DestroyBuffer(b.d,buffer,NULL);b.FreeMemory(b.d,allocation,NULL);b.DestroySemaphore(b.d,input,NULL);for(unsigned n=0;n<Producers;n++){a.DestroySemaphore(a.d,output[n],NULL);a.DestroySemaphore(a.d,gate[n],NULL);}b.DestroyDevice(b.d,NULL);a.DestroyDevice(a.d,NULL);DestroyInstance(instance,NULL);return 0;
}
