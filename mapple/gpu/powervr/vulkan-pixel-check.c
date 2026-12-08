/* Offscreen graphics pipeline through Vulkan 1.0. The shader encodes pixel
 * coordinates; verify its color attachment through a CPU-visible transfer.
 * Usage: vulkan-pixel-check <Vulkan ICD/loader dylib> [vendor ID in hex]. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan_core.h>
#include "vulkan-pixel-check.h"

enum { WIDTH = MPVR_PIXEL_WIDTH, HEIGHT = MPVR_PIXEL_HEIGHT, IMAGE_BYTES = WIDTH * HEIGHT * 4 };
static const uint32_t vert[] =
#include "vert.inc"
    ;
static const uint32_t frag[] =
#include "frag.inc"
    ;
#define CHECK(call)                                                                                          \
    do {                                                                                                     \
        VkResult check_ = (call);                                                                            \
        if (check_ != VK_SUCCESS) {                                                                          \
            fprintf(stderr, "%s returned %d\n", #call, check_);                                              \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
#define VKLOAD(fn)                                                                                           \
    PFN_vk##fn fn = (PFN_vk##fn)get(instance, "vk" #fn);                                                     \
    if (!fn) {                                                                                               \
        fprintf(stderr, "Missing vk%s\n", #fn);                                                              \
        return 1;                                                                                            \
    }

static int has_extension(const VkExtensionProperties *props, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; ++i)
        if (!strcmp(props[i].extensionName, name))
            return 1;
    return 0;
}
static uint32_t memory_type(const VkPhysicalDeviceMemoryProperties *m, uint32_t mask,
                            VkMemoryPropertyFlags req)
{
    for (uint32_t i = 0; i < m->memoryTypeCount; ++i)
        if ((mask & (1u << i)) && (m->memoryTypes[i].propertyFlags & req) == req)
            return i;
    return UINT32_MAX;
}
static int verify_triangle(const char *driver, uint32_t expected, uint8_t *output, size_t output_size,
                           const char *cache_path, int cache_load)
{
    if (!driver || (output && output_size < IMAGE_BYTES)) return 2;
    void *lib = dlopen(driver, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!get)
        get = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    if (!get)
        return 2;
    VkInstance instance = VK_NULL_HANDLE;
    VKLOAD(CreateInstance) VKLOAD(EnumerateInstanceExtensionProperties) uint32_t n = 0;
    CHECK(EnumerateInstanceExtensionProperties(NULL, &n, NULL));
    VkExtensionProperties *ext = calloc(n ? n : 1, sizeof(*ext));
    if (!ext)
        return 1;
    CHECK(EnumerateInstanceExtensionProperties(NULL, &n, ext));
    const char *portable = "VK_KHR_portability_enumeration";
    int uses_portable = has_extension(ext, n, portable);
    free(ext);
    VkApplicationInfo ai = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                            .pApplicationName = "GPU pixel check",
                            .apiVersion = VK_API_VERSION_1_0};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pApplicationInfo = &ai,
                               .flags = uses_portable ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0,
                               .enabledExtensionCount = uses_portable ? 1u : 0u,
                               .ppEnabledExtensionNames = uses_portable ? &portable : NULL};
    CHECK(CreateInstance(&ci, NULL, &instance));
    VKLOAD(EnumeratePhysicalDevices)
    VKLOAD(GetPhysicalDeviceProperties) VKLOAD(GetPhysicalDeviceQueueFamilyProperties) VKLOAD(
        EnumerateDeviceExtensionProperties) VKLOAD(GetPhysicalDeviceMemoryProperties) VKLOAD(CreateDevice)
        VKLOAD(GetDeviceQueue) VKLOAD(CreateImage) VKLOAD(GetImageMemoryRequirements) VKLOAD(AllocateMemory)
            VKLOAD(BindImageMemory) VKLOAD(CreateImageView) VKLOAD(CreateBuffer)
                VKLOAD(GetBufferMemoryRequirements) VKLOAD(BindBufferMemory) VKLOAD(CreateRenderPass)
                    VKLOAD(CreateFramebuffer) VKLOAD(CreateShaderModule) VKLOAD(CreatePipelineLayout) VKLOAD(
                        CreateGraphicsPipelines) VKLOAD(CreateCommandPool) VKLOAD(AllocateCommandBuffers)
                        VKLOAD(BeginCommandBuffer) VKLOAD(CmdBeginRenderPass) VKLOAD(CmdBindPipeline)
                            VKLOAD(CmdDraw) VKLOAD(CmdEndRenderPass) VKLOAD(CmdCopyImageToBuffer)
                                VKLOAD(CmdPipelineBarrier) VKLOAD(EndCommandBuffer) VKLOAD(CreateFence)
                                    VKLOAD(QueueSubmit) VKLOAD(WaitForFences) VKLOAD(MapMemory)
                                        VKLOAD(InvalidateMappedMemoryRanges) VKLOAD(UnmapMemory)
                                            VKLOAD(DestroyFence) VKLOAD(DestroyCommandPool)
                                                VKLOAD(DestroyPipeline) VKLOAD(DestroyPipelineLayout)
                                                    VKLOAD(DestroyShaderModule) VKLOAD(DestroyFramebuffer)
                                                        VKLOAD(DestroyRenderPass) VKLOAD(DestroyBuffer)
                                                            VKLOAD(DestroyImageView) VKLOAD(DestroyImage)
                                                                VKLOAD(FreeMemory) VKLOAD(DestroyDevice)
                                                                    VKLOAD(DestroyInstance)
                                                                        CHECK(EnumeratePhysicalDevices(
                                                                            instance, &n, NULL));
    if (!n)
        return 2;
    VkPhysicalDevice *devices = calloc(n, sizeof(*devices));
    if (!devices)
        return 1;
    CHECK(EnumeratePhysicalDevices(instance, &n, devices));
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    uint32_t family = 0;
    for (uint32_t i = 0; i < n && !gpu; ++i) {
        VkPhysicalDeviceProperties props;
        GetPhysicalDeviceProperties(devices[i], &props);
        if ((expected && expected != props.vendorID) ||
            (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU &&
             props.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU))
            continue;
        uint32_t nq = 0;
        GetPhysicalDeviceQueueFamilyProperties(devices[i], &nq, NULL);
        VkQueueFamilyProperties *qs = calloc(nq ? nq : 1, sizeof(*qs));
        if (!qs)
            return 1;
        GetPhysicalDeviceQueueFamilyProperties(devices[i], &nq, qs);
        for (uint32_t j = 0; j < nq; ++j)
            if (qs[j].queueCount && (qs[j].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                gpu = devices[i];
                family = j;
                printf("Graphics device %s vendor=0x%x\n", props.deviceName, props.vendorID);
                break;
            }
        free(qs);
    }
    free(devices);
    if (!gpu) {
        fprintf(stderr, "No matching hardware graphics queue\n");
        return 2;
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                   .queueFamilyIndex = family,
                                   .queueCount = 1,
                                   .pQueuePriorities = &priority};
    CHECK(EnumerateDeviceExtensionProperties(gpu, NULL, &n, NULL));
    ext = calloc(n ? n : 1, sizeof(*ext));
    if (!ext)
        return 1;
    CHECK(EnumerateDeviceExtensionProperties(gpu, NULL, &n, ext));
    const char *subset = "VK_KHR_portability_subset";
    int needs_subset = has_extension(ext, n, subset);
    free(ext);
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = needs_subset ? 1u : 0u,
                              .ppEnabledExtensionNames = needs_subset ? &subset : NULL};
    VkDevice device;
    CHECK(CreateDevice(gpu, &dci, NULL, &device));
    VkQueue queue;
    GetDeviceQueue(device, family, 0, &queue);
    VKLOAD(CreatePipelineCache) VKLOAD(GetPipelineCacheData) VKLOAD(DestroyPipelineCache)
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    void *initial_data = NULL;
    size_t initial_size = 0;
    if (cache_path && cache_load) {
        FILE *file = fopen(cache_path, "rb");
        if (!file) { perror("open pipeline cache"); return 2; }
        if (fseek(file, 0, SEEK_END)) { fclose(file); return 2; }
        long length = ftell(file);
        if (length <= 0 || length > (128 << 20) || fseek(file, 0, SEEK_SET)) {
            fclose(file); return 2;
        }
        initial_size = (size_t)length;
        initial_data = malloc(initial_size);
        if (!initial_data || fread(initial_data, 1, initial_size, file) != initial_size) {
            fclose(file); free(initial_data); return 2;
        }
        fclose(file);
    }
    if (cache_path) {
        VkPipelineCacheCreateInfo cache_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
            .initialDataSize = initial_size, .pInitialData = initial_data};
        CHECK(CreatePipelineCache(device, &cache_info, NULL, &pipeline_cache));
    }
    VkPhysicalDeviceMemoryProperties memory;
    GetPhysicalDeviceMemoryProperties(gpu, &memory);
    VkImage image;
    VkDeviceMemory image_memory, read_memory;
    VkBuffer readback;
    VkImageView view;
    VkImageCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = VK_FORMAT_R8G8B8A8_UNORM,
                             .extent = {WIDTH, HEIGHT, 1},
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    CHECK(CreateImage(device, &ici, NULL, &image));
    VkMemoryRequirements mr;
    GetImageMemoryRequirements(device, image, &mr);
    uint32_t type = memory_type(&memory, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == UINT32_MAX)
        type = memory_type(&memory, mr.memoryTypeBits, 0);
    if (type == UINT32_MAX)
        return 1;
    VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = type};
    CHECK(AllocateMemory(device, &alloc, NULL, &image_memory));
    CHECK(BindImageMemory(device, image, image_memory, 0));
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = ici.format,
                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    CHECK(CreateImageView(device, &vci, NULL, &view));
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                              .size = IMAGE_BYTES,
                              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    CHECK(CreateBuffer(device, &bci, NULL, &readback));
    GetBufferMemoryRequirements(device, readback, &mr);
    alloc.allocationSize = mr.size;
    alloc.memoryTypeIndex =
        memory_type(&memory, mr.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (alloc.memoryTypeIndex == UINT32_MAX)
        alloc.memoryTypeIndex = memory_type(&memory, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if (alloc.memoryTypeIndex == UINT32_MAX)
        return 1;
    CHECK(AllocateMemory(device, &alloc, NULL, &read_memory));
    CHECK(BindBufferMemory(device, readback, read_memory, 0));
    VkAttachmentDescription att = {.format = ici.format,
                                   .samples = VK_SAMPLE_COUNT_1_BIT,
                                   .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                   .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                   .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                   .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                   .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                   .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                                .colorAttachmentCount = 1,
                                .pColorAttachments = &ref};
    VkSubpassDependency dep = {.srcSubpass = 0,
                               .dstSubpass = VK_SUBPASS_EXTERNAL,
                               .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
                               .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
    VkRenderPassCreateInfo rci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                  .attachmentCount = 1,
                                  .pAttachments = &att,
                                  .subpassCount = 1,
                                  .pSubpasses = &sub,
                                  .dependencyCount = 1,
                                  .pDependencies = &dep};
    VkRenderPass pass;
    CHECK(CreateRenderPass(device, &rci, NULL, &pass));
    VkFramebufferCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                   .renderPass = pass,
                                   .attachmentCount = 1,
                                   .pAttachments = &view,
                                   .width = WIDTH,
                                   .height = HEIGHT,
                                   .layers = 1};
    VkFramebuffer fb;
    CHECK(CreateFramebuffer(device, &fci, NULL, &fb));
    VkShaderModuleCreateInfo sci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(vert), .pCode = vert};
    VkShaderModule vs, fs;
    CHECK(CreateShaderModule(device, &sci, NULL, &vs));
    sci.codeSize = sizeof(frag);
    sci.pCode = frag;
    CHECK(CreateShaderModule(device, &sci, NULL, &fs));
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs,
         .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs,
         .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType =
                                                   VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, 0, WIDTH, HEIGHT, 0, 1};
    VkRect2D rect = {{0, 0}, {WIDTH, HEIGHT}};
    VkPipelineViewportStateCreateInfo vcs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             .viewportCount = 1,
                                             .pViewports = &vp,
                                             .scissorCount = 1,
                                             .pScissors = &rect};
    VkPipelineRasterizationStateCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType =
                                                   VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState blend = {.colorWriteMask = 15};
    VkPipelineColorBlendStateCreateInfo bc = {.sType =
                                                  VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1,
                                              .pAttachments = &blend};
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout;
    CHECK(CreatePipelineLayout(device, &lci, NULL, &layout));
    VkGraphicsPipelineCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .stageCount = 2,
                                        .pStages = stages,
                                        .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia,
                                        .pViewportState = &vcs,
                                        .pRasterizationState = &rs,
                                        .pMultisampleState = &ms,
                                        .pColorBlendState = &bc,
                                        .layout = layout,
                                        .renderPass = pass};
    VkPipeline pipeline;
    struct timespec began, ended;
    clock_gettime(CLOCK_MONOTONIC, &began);
    CHECK(CreateGraphicsPipelines(device, pipeline_cache, 1, &pci, NULL, &pipeline));
    clock_gettime(CLOCK_MONOTONIC, &ended);
    if (cache_path) {
        printf("Pipeline cache %s: %zu initial bytes; pipeline %lld us\n",
            cache_load ? "load" : "save", initial_size,
            (long long)(ended.tv_sec - began.tv_sec) * 1000000 + (ended.tv_nsec - began.tv_nsec) / 1000);
        if (!cache_load) {
            size_t length = 0;
            CHECK(GetPipelineCacheData(device, pipeline_cache, &length, NULL));
            if (!length || length > (128 << 20)) return 2;
            void *data = malloc(length);
            if (!data) return 2;
            CHECK(GetPipelineCacheData(device, pipeline_cache, &length, data));
            FILE *file = fopen(cache_path, "wb");
            if (!file) { perror("save pipeline cache"); free(data); return 2; }
            int failed = fwrite(data, 1, length, file) != length;
            failed |= fclose(file) != 0;
            free(data);
            if (failed) return 2;
            printf("Saved %zu pipeline cache bytes\n", length);
        }
        fflush(stdout);
    }
    VkCommandPoolCreateInfo poolinfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                        .queueFamilyIndex = family};
    VkCommandPool pool;
    CHECK(CreateCommandPool(device, &poolinfo, NULL, &pool));
    VkCommandBufferAllocateInfo cbinfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                          .commandPool = pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                          .commandBufferCount = 1};
    VkCommandBuffer cb;
    CHECK(AllocateCommandBuffers(device, &cbinfo, &cb));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(BeginCommandBuffer(cb, &begin));
    VkClearValue clear = {.color = {{0.25f, 0.25f, 0.25f, 0.25f}}};
    VkRenderPassBeginInfo render = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                    .renderPass = pass,
                                    .framebuffer = fb,
                                    .renderArea = rect,
                                    .clearValueCount = 1,
                                    .pClearValues = &clear};
    CmdBeginRenderPass(cb, &render, VK_SUBPASS_CONTENTS_INLINE);
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    CmdDraw(cb, 3, 1, 0, 0);
    CmdEndRenderPass(cb);
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .imageExtent = {WIDTH, HEIGHT, 1}};
    CmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0,
                       NULL, 0, NULL);
    CHECK(EndCommandBuffer(cb));
    VkFence fence;
    VkFenceCreateInfo fenceinfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(CreateFence(device, &fenceinfo, NULL, &fence));
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    CHECK(QueueSubmit(queue, 1, &submit, fence));
    CHECK(WaitForFences(device, 1, &fence, VK_TRUE, 8000000000ull));
    void *map;
    CHECK(MapMemory(device, read_memory, 0, VK_WHOLE_SIZE, 0, &map));
    VkMappedMemoryRange range = {
        .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = read_memory, .size = VK_WHOLE_SIZE};
    CHECK(InvalidateMappedMemoryRanges(device, 1, &range));
    const uint8_t *bytes = map;
    unsigned good = 0;
    for (unsigned y = 0; y < HEIGHT; y++)
        for (unsigned x = 0; x < WIDTH; x++) {
            const uint8_t want[4] = {(x & 1) ? 255 : 0, (y & 1) ? 255 : 0, ((x ^ y) & 1) ? 255 : 0, 255};
            if (!memcmp(bytes + 4 * (y * WIDTH + x), want, 4))
                good++;
        }
    if (output && good == WIDTH * HEIGHT) memcpy(output, bytes, IMAGE_BYTES);
    UnmapMemory(device, read_memory);
    DestroyFence(device, fence, NULL);
    DestroyCommandPool(device, pool, NULL);
    DestroyPipeline(device, pipeline, NULL);
    DestroyPipelineLayout(device, layout, NULL);
    DestroyShaderModule(device, vs, NULL);
    DestroyShaderModule(device, fs, NULL);
    DestroyFramebuffer(device, fb, NULL);
    DestroyRenderPass(device, pass, NULL);
    DestroyBuffer(device, readback, NULL);
    DestroyImageView(device, view, NULL);
    DestroyImage(device, image, NULL);
    FreeMemory(device, read_memory, NULL);
    FreeMemory(device, image_memory, NULL);
    if (pipeline_cache) DestroyPipelineCache(device, pipeline_cache, NULL);
    free(initial_data);
    DestroyDevice(device, NULL);
    DestroyInstance(instance, NULL);
    printf("Vulkan shader readback: %u/%u exact RGBA pixels\n", good, WIDTH * HEIGHT);
    return good == WIDTH * HEIGHT ? 0 : 1;
}

int mpvr_verify_triangle(const char *driver, uint32_t expected, uint8_t *output, size_t output_size)
{
    return verify_triangle(driver, expected, output, output_size, NULL, 0);
}

#ifndef MPVR_PIXEL_CHECK_LIBRARY
int main(int argc, char **argv)
{
    if (argc == 4 && (!strcmp(argv[2], "--cache-save") || !strcmp(argv[2], "--cache-load")))
        return verify_triangle(argv[1], 0, NULL, 0, argv[3], !strcmp(argv[2], "--cache-load"));
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: %s <Vulkan library> [vendor ID, hex | --cache-save FILE | --cache-load FILE]\n", argv[0]); return 2;
    }
    return mpvr_verify_triangle(argv[1], argc == 3 ? (uint32_t)strtoul(argv[2], NULL, 16) : 0, NULL, 0);
}
#endif
