// SPDX-License-Identifier: GPL-3.0-or-later
// Asks the vendor Vulkan driver, through the system MapplePVRMetal bundle's ICD, whether an IOSurface's
// dma-buf can hold a linear image in place: format features, the external LINEAR image query and the
// linear image's real row pitch and memory requirements, next to the IOSurface's own row pitch.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <IOSurface/IOSurfaceRef.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BUNDLE "/System/Library/Extensions/MapplePVRMetal.bundle"
#define LOAD(name) PFN_##name name = (PFN_##name)get(instance, #name)
#define DEV(name) PFN_##name name = (PFN_##name)gdpa(device, #name)

static void num(CFMutableDictionaryRef d, CFStringRef key, int value) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

static size_t surfaceRow(int w, int h, unsigned fourcc) {
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    num(d, kIOSurfaceWidth, w); num(d, kIOSurfaceHeight, h); num(d, kIOSurfaceBytesPerElement, 4); num(d, kIOSurfacePixelFormat, (int)fourcc);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(d);
    if (!s) return 0;
    size_t row = IOSurfaceGetBytesPerRow(s);
    CFRelease(s);
    return row;
}

int main(void) {
    setenv("ACOMPAT_ROOT", BUNDLE "/Android", 1);
    setenv("ACOMPAT_VULKAN_HAL", BUNDLE "/Android/vendor/lib64/hw/vulkan.mtk.so", 1);
    setenv("HYBRIS_LINKER_DIR", BUNDLE "/Frameworks/MappleAndroidLinker.framework", 1);
    setenv("HYBRIS_BUILD_PROP", BUNDLE "/Android/vendor/build.prop", 1);
    setenv("HYBRIS_LD_LIBRARY_PATH", BUNDLE "/Android/vendor/lib64:" BUNDLE "/Android/vendor/lib64/hw:" BUNDLE "/Android/system/lib64", 1);
    setenv("ACOMPAT_DEVICE", "xnu", 1);
    void *dso = dlopen(BUNDLE "/Frameworks/MappleVulkan.framework/MappleVulkan", RTLD_NOW | RTLD_LOCAL);
    if (!dso) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)dlsym(dso, "vkGetInstanceProcAddr");
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)get(NULL, "vkCreateInstance");
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    if (create(&ci, NULL, &instance)) return 3;
    LOAD(vkEnumeratePhysicalDevices);
    uint32_t count = 1; VkPhysicalDevice p;
    if (vkEnumeratePhysicalDevices(instance, &count, &p) < 0 || !count) return 3;
    LOAD(vkGetPhysicalDeviceFormatProperties);
    LOAD(vkGetPhysicalDeviceImageFormatProperties2);
    const VkFormat formats[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB};
    const char *names[] = {"BGRA8", "RGBA8", "BGRA8_SRGB"};
    for (int f = 0; f < 3; f++) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(p, formats[f], &fp);
        printf("%s linear=%#x optimal=%#x buffer=%#x\n", names[f], fp.linearTilingFeatures, fp.optimalTilingFeatures, fp.bufferFeatures);
        const VkImageUsageFlags usages[] = {
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,
        };
        for (int u = 0; u < 3; u++) for (int ext = 0; ext < 2; ext++) {
            VkPhysicalDeviceExternalImageFormatInfo ei = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
                .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
            VkPhysicalDeviceImageFormatInfo2 info = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, .pNext = ext ? &ei : NULL,
                .format = formats[f], .type = VK_IMAGE_TYPE_2D, .tiling = VK_IMAGE_TILING_LINEAR, .usage = usages[u]};
            VkExternalImageFormatProperties ep = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
            VkImageFormatProperties2 props = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = ext ? &ep : NULL};
            VkResult r = vkGetPhysicalDeviceImageFormatProperties2(p, &info, &props);
            printf("  linear usage=%#x dmabuf=%d -> %d max=%ux%u ext-features=%#x compatible=%#x\n", usages[u], ext, r,
                props.imageFormatProperties.maxExtent.width, props.imageFormatProperties.maxExtent.height,
                ep.externalMemoryProperties.externalMemoryFeatures, ep.externalMemoryProperties.compatibleHandleTypes);
        }
    }
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    uint32_t n = 0; vkGetPhysicalDeviceQueueFamilyProperties(p, &n, NULL);
    const char *extensions[] = {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf"};
    float priority = 1;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
        .enabledExtensionCount = 2, .ppEnabledExtensionNames = extensions};
    LOAD(vkCreateDevice); LOAD(vkGetDeviceProcAddr);
    VkDevice device;
    if (vkCreateDevice(p, &di, NULL, &device)) return 4;
    PFN_vkGetDeviceProcAddr gdpa = vkGetDeviceProcAddr;
    DEV(vkCreateImage); DEV(vkGetImageSubresourceLayout); DEV(vkGetImageMemoryRequirements2); DEV(vkDestroyImage);
    const int widths[] = {64, 375, 750, 1080, 1088, 1170, 2400};
    for (int f = 0; f < 2; f++) for (int w = 0; w < 7; w++) {
        VkExternalMemoryImageCreateInfo emi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
        VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &emi, .imageType = VK_IMAGE_TYPE_2D,
            .format = formats[f], .extent = {widths[w], 240, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = 1,
            .tiling = VK_IMAGE_TILING_LINEAR, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
        VkImage image;
        VkResult r = vkCreateImage(device, &ic, NULL, &image);
        if (r) { printf("%s %d: create %d\n", names[f], widths[w], r); continue; }
        VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout layout;
        vkGetImageSubresourceLayout(device, image, &sub, &layout);
        VkMemoryDedicatedRequirements ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 req = {.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &ded};
        VkImageMemoryRequirementsInfo2 ri = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, .image = image};
        vkGetImageMemoryRequirements2(device, &ri, &req);
        printf("%s w=%d: offset=%llu pitch=%llu size=%llu | mem size=%llu align=%llu types=%#x dedicated pref=%u req=%u | IOSurface row=%zu\n",
            names[f], widths[w], (unsigned long long)layout.offset, (unsigned long long)layout.rowPitch, (unsigned long long)layout.size,
            (unsigned long long)req.memoryRequirements.size, (unsigned long long)req.memoryRequirements.alignment,
            req.memoryRequirements.memoryTypeBits, ded.prefersDedicatedAllocation, ded.requiresDedicatedAllocation,
            surfaceRow(widths[w], 240, f ? 0x52474241 : 0x42475241));
        vkDestroyImage(device, image, NULL);
    }
    return 0;
}
