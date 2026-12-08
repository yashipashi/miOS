// SPDX-License-Identifier: GPL-3.0-or-later
// Binds a LINEAR VK_FORMAT_B8G8R8A8_UNORM image to an IOSurface's imported dma-buf (the IOSurface's own row
// pitch equal to the image's), clears it with vkCmdClearColorImage and then a render pass clear of a sub-rect,
// and checks every pixel of the IOSurface from the CPU. Usage: linear-bind-probe WIDTH HEIGHT.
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

    VkExternalMemoryImageCreateInfo emi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &emi, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_B8G8R8A8_UNORM, .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = 1,
        .tiling = VK_IMAGE_TILING_LINEAR, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage image;
    CHECK(vkCreateImage(device, &ic, NULL, &image));
    VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout layout;
    vkGetImageSubresourceLayout(device, image, &sub, &layout);
    VkMemoryRequirements needs;
    vkGetImageMemoryRequirements(device, image, &needs);
    VkMemoryFdPropertiesKHR fdp = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    CHECK(vkGetMemoryFdPropertiesKHR(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, exported.fd, &fdp));
    printf("surface %dx%d row=%zu alloc=%zu | image pitch=%llu size=%llu needs=%llu types=%#x fd types=%#x\n", W, H, row, size,
        (unsigned long long)layout.rowPitch, (unsigned long long)layout.size, (unsigned long long)needs.size, needs.memoryTypeBits, fdp.memoryTypeBits);
    if (layout.rowPitch != row) { printf("pitch differs: not in place\n"); return 3; }
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(p, &mp);
    uint32_t type = 0;
    while (type < mp.memoryTypeCount && !((1u << type) & needs.memoryTypeBits & fdp.memoryTypeBits)) type++;
    if (type == mp.memoryTypeCount || needs.size > size) { printf("no memory type / too small\n"); return 4; }
    VkImportMemoryFdInfoKHR imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = exported.fd};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = size, .memoryTypeIndex = type};
    VkDeviceMemory memory;
    CHECK(vkAllocateMemory(device, &ai, NULL, &memory));
    CHECK(vkBindImageMemory(device, image, memory, 0));

    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_B8G8R8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView view;
    CHECK(vkCreateImageView(device, &vi, NULL, &view));
    VkAttachmentDescription att = {.format = VK_FORMAT_B8G8R8A8_UNORM, .samples = 1, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref};
    VkRenderPassCreateInfo rpi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &att,
        .subpassCount = 1, .pSubpasses = &sp};
    VkRenderPass pass;
    CHECK(vkCreateRenderPass(device, &rpi, NULL, &pass));
    VkFramebufferCreateInfo fbi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass, .attachmentCount = 1,
        .pAttachments = &view, .width = W, .height = H, .layers = 1};
    VkFramebuffer fb;
    CHECK(vkCreateFramebuffer(device, &fbi, NULL, &fb));

    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0};
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(device, &pi, NULL, &pool));
    VkCommandBufferAllocateInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    CHECK(vkAllocateCommandBuffers(device, &cbi, &cmd));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cmd, &begin));
    VkImageMemoryBarrier acquire = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT, .dstQueueFamilyIndex = 0, .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &acquire);
    VkClearColorValue blue = {.float32 = {0, 0, 1, 1}};   // BGRA bytes ff 00 00 ff
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &blue, 1, &range);
    VkImageMemoryBarrier toPass = acquire;
    toPass.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toPass.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    toPass.oldLayout = toPass.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    toPass.srcQueueFamilyIndex = toPass.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &toPass);
    // A render pass over the whole image that clears a rectangle (left third, top half) to red with vkCmdClearAttachments-free
    // means: a second pass whose render area is that rectangle and whose load op clears.
    VkRenderPassBeginInfo rb = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass, .framebuffer = fb,
        .renderArea = {{0, 0}, {W, H}}};
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdEndRenderPass(cmd);
    VkAttachmentDescription clearAtt = att;
    clearAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    VkRenderPassCreateInfo rpc = rpi;
    rpc.pAttachments = &clearAtt;
    VkRenderPass clearPass;
    CHECK(vkCreateRenderPass(device, &rpc, NULL, &clearPass));
    VkClearValue red = {.color = {.float32 = {1, 0, 0, 1}}};  // BGRA bytes 00 00 ff ff
    VkRenderPassBeginInfo rc = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = clearPass, .framebuffer = fb,
        .renderArea = {{0, 0}, {W / 3, H / 2}}, .clearValueCount = 1, .pClearValues = &red};
    vkCmdBeginRenderPass(cmd, &rc, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdEndRenderPass(cmd);
    VkImageMemoryBarrier release = toPass;
    release.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    release.dstAccessMask = 0;
    release.srcQueueFamilyIndex = 0;
    release.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &release);
    CHECK(vkEndCommandBuffer(cmd));
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK(vkCreateFence(device, &fi, NULL, &fence));
    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    CHECK(vkQueueSubmit(queue, 1, &submit, fence));
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));

    sys_dcache_flush(base, size);  // clean+invalidate (DC CIVAC); nothing dirty was left in the lines
    IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL);
    unsigned bad = 0, padBad = 0;
    for (int y = 0; y < H; y++) {
        const uint32_t *line = (const uint32_t *)(base + (size_t)y * row);
        for (int x = 0; x < W; x++) {
            uint32_t want = (x < W / 3 && y < H / 2) ? 0xffff0000u : 0xff0000ffu;  // little-endian words of BGRA bytes
            if (line[x] != want && bad++ < 4) printf("pixel %d,%d = %08x want %08x\n", x, y, line[x], want);
        }
        for (size_t b = (size_t)W * 4; b < row; b++) if (base[(size_t)y * row + b] != 0x5a) padBad++;
    }
    IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
    printf("in-place linear BGRA over IOSurface dma-buf: %u/%u pixels wrong, %u padding bytes changed\n", bad, W * H, padBad);
    return bad ? 5 : 0;
}
