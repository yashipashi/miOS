// SPDX-License-Identifier: GPL-3.0-or-later
// Times one full surface copy between an IOSurface dma-buf buffer and an optimal image (what metal2vulkan's over-copy does).
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <IOSurface/IOSurfaceRef.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/ioctl.h>
#include "../../../../kernel/mediatek/common/gpu/pvr/xnu/pvr_xnu_uapi.h"

#define BUNDLE "/System/Library/Extensions/MapplePVRMetal.bundle"
#define LOAD(name) PFN_##name name = (PFN_##name)get(instance, #name)
#define DEV(name) PFN_##name name = (PFN_##name)gdpa(device, #name)
#define CHECK(x) do { VkResult r_ = (x); if (r_) { printf("%s = %d\n", #x, r_); return 10; } } while (0)
extern void sys_dcache_flush(void *, size_t);


static void num(CFMutableDictionaryRef d, CFStringRef key, int value) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

int main(int argc, char **argv) {
    if (argc != 3) return 1;
    const int W = atoi(argv[1]), H = atoi(argv[2]);
    setenv("ACOMPAT_ROOT", BUNDLE "/Android", 1);
    setenv("ACOMPAT_VULKAN_HAL", BUNDLE "/Android/vendor/lib64/hw/vulkan.mtk.so", 1);
    setenv("HYBRIS_LINKER_DIR", BUNDLE "/Frameworks/MappleAndroidLinker.framework", 1);
    setenv("HYBRIS_BUILD_PROP", BUNDLE "/Android/vendor/build.prop", 1);
    setenv("HYBRIS_LD_LIBRARY_PATH", BUNDLE "/Android/vendor/lib64:" BUNDLE "/Android/vendor/lib64/hw:" BUNDLE "/Android/system/lib64", 1);
    setenv("ACOMPAT_DEVICE", "xnu", 1);

    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    num(dict, kIOSurfaceWidth, W); num(dict, kIOSurfaceHeight, H); num(dict, kIOSurfaceBytesPerElement, 4);
    num(dict, kIOSurfacePixelFormat, 0x42475241);
    IOSurfaceRef surface = IOSurfaceCreate(dict);
    CFRelease(dict);
    if (!surface) return 2;
    const size_t row = IOSurfaceGetBytesPerRow(surface), size = IOSurfaceGetAllocSize(surface);
    uint8_t *base = IOSurfaceGetBaseAddress(surface);
    IOSurfaceLock(surface, 0, NULL); memset(base, 0x5a, size); IOSurfaceUnlock(surface, 0, NULL);
    sys_dcache_flush(base, size);
    int render = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    struct mapple_pvr_iosurface_fd exported = {IOSurfaceGetID(surface), 0, -1, 0};
    if (render < 0 || ioctl(render, MAPPLE_PVR_IOSURFACE_FD, &exported)) { perror("surface fd"); return 2; }
    close(render);

    void *dso = dlopen(BUNDLE "/Frameworks/MappleVulkan.framework/MappleVulkan", RTLD_NOW | RTLD_LOCAL);
    if (!dso) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)dlsym(dso, "vkGetInstanceProcAddr");
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)get(NULL, "vkCreateInstance");
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    CHECK(create(&ci, NULL, &instance));
    LOAD(vkEnumeratePhysicalDevices); LOAD(vkGetPhysicalDeviceMemoryProperties); LOAD(vkCreateDevice); LOAD(vkGetDeviceProcAddr);
    uint32_t count = 1; VkPhysicalDevice p;
    CHECK(vkEnumeratePhysicalDevices(instance, &count, &p));
    const char *extensions[] = {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf", "VK_EXT_queue_family_foreign"};
    float priority = 1;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
        .enabledExtensionCount = 3, .ppEnabledExtensionNames = extensions};
    VkDevice device;
    CHECK(vkCreateDevice(p, &di, NULL, &device));
    PFN_vkGetDeviceProcAddr gdpa = vkGetDeviceProcAddr;
    DEV(vkCreateImage); DEV(vkGetImageSubresourceLayout); DEV(vkGetImageMemoryRequirements); DEV(vkGetMemoryFdPropertiesKHR);
    DEV(vkAllocateMemory); DEV(vkBindImageMemory); DEV(vkCreateCommandPool); DEV(vkAllocateCommandBuffers);
    DEV(vkBeginCommandBuffer); DEV(vkEndCommandBuffer); DEV(vkCmdPipelineBarrier); DEV(vkCmdClearColorImage);
    DEV(vkCreateImageView); DEV(vkCreateRenderPass); DEV(vkCreateFramebuffer); DEV(vkCmdBeginRenderPass); DEV(vkCmdEndRenderPass);
    DEV(vkCreateFence); DEV(vkGetDeviceQueue); DEV(vkQueueSubmit); DEV(vkWaitForFences);


    DEV(vkCreateBuffer); DEV(vkGetBufferMemoryRequirements); DEV(vkBindBufferMemory); DEV(vkCmdCopyBufferToImage); DEV(vkCmdCopyImageToBuffer); DEV(vkResetFences);
    VkExternalMemoryBufferCreateInfo ebi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ebi, .size = (VkDeviceSize)row * H,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer buf; CHECK(vkCreateBuffer(device, &bci, NULL, &buf));
    VkMemoryRequirements bneeds; vkGetBufferMemoryRequirements(device, buf, &bneeds);
    VkMemoryFdPropertiesKHR fdp = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    CHECK(vkGetMemoryFdPropertiesKHR(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, exported.fd, &fdp));
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(p, &mp);
    uint32_t type = 0; while (type < mp.memoryTypeCount && !((1u << type) & bneeds.memoryTypeBits & fdp.memoryTypeBits)) type++;
    VkImportMemoryFdInfoKHR imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = exported.fd};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = size, .memoryTypeIndex = type};
    VkDeviceMemory bmem; CHECK(vkAllocateMemory(device, &ai, NULL, &bmem)); CHECK(vkBindBufferMemory(device, buf, bmem, 0));
    VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM,
        .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = 1, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    VkImage image; CHECK(vkCreateImage(device, &ic, NULL, &image));
    VkMemoryRequirements ineeds; vkGetImageMemoryRequirements(device, image, &ineeds);
    uint32_t itype = 0; while (itype < mp.memoryTypeCount && !(((1u << itype) & ineeds.memoryTypeBits) && (mp.memoryTypes[itype].propertyFlags & 1))) itype++;
    VkMemoryAllocateInfo iai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = ineeds.size, .memoryTypeIndex = itype};
    VkDeviceMemory imem; CHECK(vkAllocateMemory(device, &iai, NULL, &imem)); CHECK(vkBindImageMemory(device, image, imem, 0));
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0};
    VkCommandPool pool; CHECK(vkCreateCommandPool(device, &pi, NULL, &pool));
    VkCommandBufferAllocateInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = 0, .commandBufferCount = 3};
    VkCommandBuffer cmds[3]; CHECK(vkAllocateCommandBuffers(device, &cbi, cmds));
    VkBufferImageCopy region = {.bufferRowLength = (uint32_t)(row / 4), .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    for (int c = 0; c < 3; c++) {
        CHECK(vkBeginCommandBuffer(cmds[c], &begin));
        if (c == 0) vkCmdPipelineBarrier(cmds[c], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        if (c != 2) vkCmdCopyBufferToImage(cmds[c], buf, image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        if (c == 2) vkCmdCopyImageToBuffer(cmds[c], image, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &region);
        CHECK(vkEndCommandBuffer(cmds[c]));
    }
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence fence; CHECK(vkCreateFence(device, &fi, NULL, &fence));
    VkQueue queue; vkGetDeviceQueue(device, 0, 0, &queue);
    const char *what[3] = {"first upload", "buffer->optimal image", "optimal image->buffer"};
    for (int c = 0; c < 3; c++) for (int rep = 0; rep < (c ? 5 : 1); rep++) {
        VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmds[c]};
        struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
        CHECK(vkQueueSubmit(queue, 1, &submit, fence)); CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
        clock_gettime(CLOCK_MONOTONIC, &t1); CHECK(vkResetFences(device, 1, &fence));
        double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
        printf("%dx%d %s: %.2f ms (%.2f GB/s)\n", W, H, what[c], ms, (double)W * H * 4 / ms / 1e6);
    }
    return 0;
}
