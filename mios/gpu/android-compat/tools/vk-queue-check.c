// SPDX-License-Identifier: GPL-3.0-or-later
// Run a transfer through the selected Vulkan driver and verify every word.
// Usage: vk-queue-check /path/to/driver-or-loader.dylib [copy]
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

#define CHECK(expr) do { VkResult result = (expr); if (result != VK_SUCCESS) { \
    fprintf(stderr, "%s returned %d\n", #expr, result); return 1; } } while (0)
#define LOAD(name) PFN_vk##name name = (PFN_vk##name)get(instance, "vk" #name); \
    if (!name) { fprintf(stderr, "Missing vk%s\n", #name); return 1; }

enum { wordCount = 4096 };

static uint32_t source_word(unsigned index)
{
    return (index + 1U) * UINT32_C(0x9e3779b9) ^ UINT32_C(0x86ebca6b);
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3 || (argc == 3 && strcmp(argv[2], "copy"))) {
        fprintf(stderr, "usage: vk-queue-check DRIVER [copy]\n"); return 2;
    }
    int copy = argc == 3;
    setvbuf(stdout, NULL, _IONBF, 0);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!get) get = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    if (!get) { fprintf(stderr, "No Vulkan entry point\n"); return 1; }

    VkInstance instance = VK_NULL_HANDLE;
    LOAD(CreateInstance)
    VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    CHECK(CreateInstance(&ci, NULL, &instance));
    LOAD(EnumeratePhysicalDevices) LOAD(GetPhysicalDeviceProperties)
    LOAD(GetPhysicalDeviceMemoryProperties) LOAD(GetPhysicalDeviceQueueFamilyProperties)
    LOAD(CreateDevice) LOAD(GetDeviceQueue) LOAD(CreateBuffer) LOAD(GetBufferMemoryRequirements)
    LOAD(AllocateMemory) LOAD(BindBufferMemory) LOAD(MapMemory) LOAD(UnmapMemory)
    LOAD(FlushMappedMemoryRanges) LOAD(InvalidateMappedMemoryRanges) LOAD(CreateCommandPool)
    LOAD(AllocateCommandBuffers) LOAD(BeginCommandBuffer) LOAD(CmdFillBuffer)
    LOAD(CmdPipelineBarrier) LOAD(EndCommandBuffer) LOAD(CreateFence) LOAD(QueueSubmit)
    LOAD(WaitForFences) LOAD(DestroyFence) LOAD(DestroyCommandPool) LOAD(DestroyBuffer)
    LOAD(FreeMemory) LOAD(DestroyDevice) LOAD(DestroyInstance)

    uint32_t count = 0;
    CHECK(EnumeratePhysicalDevices(instance, &count, NULL));
    if (count != 1) { fprintf(stderr, "Expected one device for this driver, found %u\n", count); return 1; }
    VkPhysicalDevice physical;
    CHECK(EnumeratePhysicalDevices(instance, &count, &physical));
    VkPhysicalDeviceProperties props;
    GetPhysicalDeviceProperties(physical, &props);
    printf("Vulkan device %s vendor=0x%x type=%u\n", props.deviceName, props.vendorID, props.deviceType);
    uint32_t familyCount = 0;
    GetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, NULL);
    VkQueueFamilyProperties *families = calloc(familyCount, sizeof(*families));
    if (!families) return 1;
    GetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, families);
    uint32_t family = 0;
    for (; family < familyCount; ++family) {
        VkQueueFlags usable = VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        if (families[family].queueCount && (families[family].queueFlags & usable)) break;
    }
    free(families);
    if (family == familyCount) { fprintf(stderr, "No transfer-capable queue\n"); return 1; }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci };
    VkDevice device;
    CHECK(CreateDevice(physical, &dci, NULL, &device));
    VkQueue queue;
    GetDeviceQueue(device, family, 0, &queue);
    const VkDeviceSize outputBytes = wordCount * sizeof(uint32_t);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = copy ? 2 * outputBytes : outputBytes, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (copy) bci.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBuffer buffer;
    CHECK(CreateBuffer(device, &bci, NULL, &buffer));
    VkMemoryRequirements req;
    VkPhysicalDeviceMemoryProperties memoryInfo;
    GetBufferMemoryRequirements(device, buffer, &req);
    GetPhysicalDeviceMemoryProperties(physical, &memoryInfo);
    uint32_t type = 0;
    for (; type < memoryInfo.memoryTypeCount; ++type) {
        if ((req.memoryTypeBits & (1u << type)) &&
            (memoryInfo.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) break;
    }
    if (type == memoryInfo.memoryTypeCount) { fprintf(stderr, "No host-visible buffer memory\n"); return 1; }
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = type };
    VkDeviceMemory memory;
    CHECK(AllocateMemory(device, &ai, NULL, &memory));
    CHECK(BindBufferMemory(device, buffer, memory, 0));
    void *mapped;
    CHECK(MapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    uint32_t *words = mapped;
    uint32_t *output = copy ? words + wordCount : words;
    for (unsigned i = 0; i < wordCount; ++i) {
        output[i] = 0xfeed0000u + i;
        if (copy) words[i] = source_word(i);
    }
    VkMappedMemoryRange range = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
        .memory = memory, .size = VK_WHOLE_SIZE };
    CHECK(FlushMappedMemoryRanges(device, 1, &range));
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    VkCommandPool pool;
    CHECK(CreateCommandPool(device, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    CHECK(AllocateCommandBuffers(device, &cai, &cmd));
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CHECK(BeginCommandBuffer(cmd, &begin));
    const uint32_t patterns[2] = { 0x61cebf28, 0xc4079e13 };
    if (copy) {
        LOAD(CmdCopyBuffer)
        /* Disjoint half-buffer ranges, including when source and destination
         * refer to the same VkBuffer. Reverse block order to verify offsets. */
        VkBufferCopy regions[] = {
            {.srcOffset = outputBytes / 2, .dstOffset = outputBytes, .size = outputBytes / 2},
            {.srcOffset = 0, .dstOffset = outputBytes + outputBytes / 2, .size = outputBytes / 2}
        };
        CmdCopyBuffer(cmd, buffer, buffer, 2, regions);
    } else {
        for (unsigned i = 0; i < 2; ++i)
            CmdFillBuffer(cmd, buffer, i * (outputBytes / 2), outputBytes / 2, patterns[i]);
    }
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    CHECK(EndCommandBuffer(cmd));
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    CHECK(CreateFence(device, &fci, NULL, &fence));
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    CHECK(QueueSubmit(queue, 1, &submit, fence));
    CHECK(WaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)));
    CHECK(InvalidateMappedMemoryRanges(device, 1, &range));
    unsigned matches = 0, original = 0, sourceMatches = 0;
    for (unsigned i = 0; i < wordCount; ++i) {
        uint32_t expected = copy ? source_word((i + wordCount / 2) % wordCount) : patterns[i / (wordCount / 2)];
        matches += output[i] == expected;
        original += output[i] == 0xfeed0000u + i;
        if (copy) sourceMatches += words[i] == source_word(i);
    }
    if (copy)
        printf("GPU buffer copy: %u/%u destination words match, %u unchanged, %u/%u source words intact\n",
               matches, wordCount, original, sourceMatches, wordCount);
    else
        printf("Completed transfer: %u/%u words match the two GPU commands\n", matches, wordCount);
    UnmapMemory(device, memory);
    DestroyFence(device, fence, NULL);
    DestroyCommandPool(device, pool, NULL);
    DestroyBuffer(device, buffer, NULL);
    FreeMemory(device, memory, NULL);
    DestroyDevice(device, NULL);
    DestroyInstance(instance, NULL);
    dlclose(lib);
    return matches == wordCount && (!copy || sourceMatches == wordCount) ? 0 : 1;
}
