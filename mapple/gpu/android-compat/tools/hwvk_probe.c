// SPDX-License-Identifier: GPL-3.0-or-later
// Milestone 1 probe: load the stock PowerVR Vulkan HAL (vulkan.mtk.so and its DT_NEEDED closure) through
// libhybris + the Darwin shim, open the hwvulkan device and call the Vulkan entry points in order until the
// first one that needs the kernel driver. Prints where that is.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#include "acompat.h"

extern void *android_dlopen(const char *filename, int flag);
extern void *android_dlsym(void *handle, const char *symbol);
extern const char *android_dlerror(void);

// hardware/hardware.h + hardware/hwvulkan.h (Android, Apache-2.0), 64-bit layouts
typedef struct hw_module_t hw_module_t;
typedef struct hw_device_t {
	uint32_t tag, version;
	hw_module_t *module;
	uint64_t reserved[12];
	int (*close)(struct hw_device_t *);
} hw_device_t;
typedef struct { int (*open)(const hw_module_t *, const char *id, hw_device_t **dev); } hw_module_methods_t;
struct hw_module_t {
	uint32_t tag;
	uint16_t module_api_version, hal_api_version;
	const char *id, *name, *author;
	hw_module_methods_t *methods;
	void *dso;
	uint64_t reserved[32 - 7];
};
typedef struct { char extensionName[256]; uint32_t specVersion; } VkExtensionProperties;
typedef int32_t VkResult;
typedef void (*PFN_void)(void);
typedef struct {
	hw_device_t common;
	VkResult (*EnumerateInstanceExtensionProperties)(const char *layer, uint32_t *count, VkExtensionProperties *p);
	VkResult (*CreateInstance)(const void *ci, const void *alloc, void **instance);
	PFN_void (*GetInstanceProcAddr)(void *instance, const char *name);
} hwvulkan_device_t;

typedef struct {
	int sType; const void *pNext; const char *pApplicationName; uint32_t applicationVersion;
	const char *pEngineName; uint32_t engineVersion; uint32_t apiVersion;
} VkApplicationInfo;
typedef struct {
	int sType; const void *pNext; uint32_t flags; const VkApplicationInfo *pApplicationInfo;
	uint32_t enabledLayerCount; const char *const *ppEnabledLayerNames;
	uint32_t enabledExtensionCount; const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;


// M3: past vkCreateInstance, against a real km (ACOMPAT_DEVICE=xnu on the phone, km on the host)
typedef struct { uint32_t propertyFlags, heapIndex; } VkMemoryType;
typedef struct { uint64_t size; uint32_t flags, pad; } VkMemoryHeap;
typedef struct {
	uint32_t memoryTypeCount; VkMemoryType memoryTypes[32];
	uint32_t memoryHeapCount; VkMemoryHeap memoryHeaps[16];
} VkPhysicalDeviceMemoryProperties;
typedef struct { uint32_t queueFlags, queueCount, timestampValidBits, w, h, d; } VkQueueFamilyProperties;
typedef struct { int sType; const void *pNext; uint32_t flags, queueFamilyIndex, queueCount; const float *pQueuePriorities; } VkDeviceQueueCreateInfo;
typedef struct {
	int sType; const void *pNext; uint32_t flags, queueCreateInfoCount; const VkDeviceQueueCreateInfo *pQueueCreateInfos;
	uint32_t enabledLayerCount; const char *const *ppEnabledLayerNames;
	uint32_t enabledExtensionCount; const char *const *ppEnabledExtensionNames; const void *pEnabledFeatures;
} VkDeviceCreateInfo;
typedef struct { int sType; const void *pNext; uint64_t allocationSize; uint32_t memoryTypeIndex; } VkMemoryAllocateInfo;

static void probe_device(hwvulkan_device_t *vk, void *inst, VkResult (*epd)(void *, uint32_t *, void **))
{
#define GIPA(name) vk->GetInstanceProcAddr(inst, name)
	void *pd = NULL;
	uint32_t one = 1;
	VkResult vr = epd(inst, &one, &pd);
	if (vr != 0 || !pd) {
		printf("FAIL: physical device handle (%d)\n", vr);
		return;
	}
	if (getenv("HWVK_CAPS")) {
		// tools/pvr_caps.c: full Properties2/Features2 dump ("CAPS " lines), for pvr-device-caps.txt
		extern void pvr_dump_caps(void *gipa, void *inst, void *pd);
		pvr_dump_caps((void *)vk->GetInstanceProcAddr, inst, pd);
	}
	printf("== step 6: vkGetPhysicalDeviceProperties / MemoryProperties / QueueFamilyProperties\n");
	static uint8_t props[4096];
	((void (*)(void *, void *))GIPA("vkGetPhysicalDeviceProperties"))(pd, props);
	uint32_t *p32 = (uint32_t *)props;
	printf("OK: '%s' api %u.%u.%u driver 0x%x vendor 0x%x device 0x%x type %u\n", (char *)(props + 20), p32[0] >> 22,
	       (p32[0] >> 12) & 0x3ff, p32[0] & 0xfff, p32[1], p32[2], p32[3], p32[4]);
	static VkPhysicalDeviceMemoryProperties mp;
	((void (*)(void *, void *))GIPA("vkGetPhysicalDeviceMemoryProperties"))(pd, &mp);
	printf("OK: %u memory heaps, %u memory types\n", mp.memoryHeapCount, mp.memoryTypeCount);
	for (uint32_t i = 0; i < mp.memoryHeapCount && i < 16; i++)
		printf("     heap %u: %llu MiB flags 0x%x\n", i, (unsigned long long)(mp.memoryHeaps[i].size >> 20), mp.memoryHeaps[i].flags);
	for (uint32_t i = 0; i < mp.memoryTypeCount && i < 32; i++)
		printf("     type %u: flags 0x%x heap %u\n", i, mp.memoryTypes[i].propertyFlags, mp.memoryTypes[i].heapIndex);
	uint32_t nq = 0;
	static VkQueueFamilyProperties qf[8];
	((void (*)(void *, uint32_t *, void *))GIPA("vkGetPhysicalDeviceQueueFamilyProperties"))(pd, &nq, NULL);
	if (nq > 8)
		nq = 8;
	((void (*)(void *, uint32_t *, void *))GIPA("vkGetPhysicalDeviceQueueFamilyProperties"))(pd, &nq, qf);
	for (uint32_t i = 0; i < nq; i++)
		printf("     queue family %u: flags 0x%x count %u\n", i, qf[i].queueFlags, qf[i].queueCount);
	if (getenv("HWVK_NO_DEVICE"))
		return;

	printf("== step 7: vkCreateDevice (queue family 0, one queue)\n");
	float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = { 2, NULL, 0, 0, 1, &prio };
	VkDeviceCreateInfo dci = { 3, NULL, 0, 1, &qci, 0, NULL, 0, NULL, NULL };
	void *dev = NULL;
	vr = ((VkResult (*)(void *, const void *, const void *, void **))GIPA("vkCreateDevice"))(pd, &dci, NULL, &dev);
	printf("%s: vkCreateDevice = %d, device %p\n", vr == 0 ? "OK" : "FAIL", vr, dev);
	if (vr != 0)
		return;
	PFN_void (*gdpa)(void *, const char *) = (PFN_void (*)(void *, const char *))GIPA("vkGetDeviceProcAddr");
#define GDPA(name) gdpa(dev, name)
	printf("== step 8: vkAllocateMemory 1 MiB (host-visible type) + vkMapMemory + write/read\n");
	uint32_t ti = 0;
	for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
		if ((mp.memoryTypes[i].propertyFlags & 0x6) == 0x6) { ti = i; break; }   // HOST_VISIBLE|HOST_COHERENT
	VkMemoryAllocateInfo mai = { 5, NULL, 1 << 20, ti };
	uint64_t mem = 0;
	vr = ((VkResult (*)(void *, const void *, const void *, uint64_t *))GDPA("vkAllocateMemory"))(dev, &mai, NULL, &mem);
	printf("%s: vkAllocateMemory(type %u) = %d\n", vr == 0 ? "OK" : "FAIL", ti, vr);
	if (vr == 0) {
		volatile uint32_t *m = NULL;
		vr = ((VkResult (*)(void *, uint64_t, uint64_t, uint64_t, uint32_t, void **))GDPA("vkMapMemory"))(dev, mem, 0, 1 << 20, 0, (void **)&m);
		printf("%s: vkMapMemory = %d at %p\n", vr == 0 ? "OK" : "FAIL", vr, (void *)m);
		if (vr == 0) {
			m[0] = 0xc0ffee01;
			m[(1 << 18) - 1] = 0x600df00d;
			printf("%s: wrote and read back %08x %08x\n", m[0] == 0xc0ffee01 && m[(1 << 18) - 1] == 0x600df00d ? "OK" : "FAIL",
			       m[0], m[(1 << 18) - 1]);
			((void (*)(void *, uint64_t))GDPA("vkUnmapMemory"))(dev, mem);
		}
		((void (*)(void *, uint64_t, const void *))GDPA("vkFreeMemory"))(dev, mem, NULL);
	}
	((void (*)(void *, const void *))GDPA("vkDestroyDevice"))(dev, NULL);
	printf("OK: vkDestroyDevice\n");
}

int main(int argc, char **argv)
{
	const char *hal = argc > 1 ? argv[1] : "/vendor/lib64/hw/vulkan.mtk.so";
	acompat_install_crash_handler();
	acompat_install_hooks();
	setvbuf(stdout, NULL, _IONBF, 0);

	printf("== step 1: load %s and its DT_NEEDED closure (constructors run)\n", hal);
	void *h = android_dlopen(hal, 2 /* RTLD_NOW */);
	if (!h) {
		printf("FAIL: %s\n", android_dlerror());
		return 1;
	}
	hw_module_t *hmi = android_dlsym(h, "HMI");
	if (!hmi) {
		printf("FAIL: no HMI: %s\n", android_dlerror());
		return 1;
	}
	printf("OK: HMI tag 0x%08x id '%s' name '%s' author '%s' module api 0x%x hal api 0x%x\n", hmi->tag, hmi->id,
	       hmi->name, hmi->author, hmi->module_api_version, hmi->hal_api_version);

	printf("== step 2: hwvulkan open(\"vk0\")\n");
	hw_device_t *dev = NULL;
	int r = hmi->methods->open(hmi, "vk0", &dev);
	if (r != 0 || !dev) {
		printf("FAIL: open = %d\n", r);
		dev_report();
		return 1;
	}
	hwvulkan_device_t *vk = (hwvulkan_device_t *)dev;
	printf("OK: hwvulkan_device_t version 0x%x\n", dev->version);

	printf("== step 3: vkEnumerateInstanceExtensionProperties\n");
	uint32_t n = 0;
	VkResult vr = vk->EnumerateInstanceExtensionProperties(NULL, &n, NULL);
	VkExtensionProperties *ext = calloc(n ? n : 1, sizeof(*ext));
	if (vr == 0)
		vr = vk->EnumerateInstanceExtensionProperties(NULL, &n, ext);
	printf("%s: VkResult %d, %u instance extensions:", vr == 0 ? "OK" : "FAIL", vr, n);
	for (uint32_t i = 0; i < n; i++)
		printf(" %s", ext[i].extensionName);
	printf("\n");

	typedef VkResult (*PFN_EnumVer)(uint32_t *);
	PFN_EnumVer ev = (PFN_EnumVer)vk->GetInstanceProcAddr(NULL, "vkEnumerateInstanceVersion");
	if (ev) {
		uint32_t ver = 0;
		ev(&ver);
		printf("OK: vkEnumerateInstanceVersion = %u.%u.%u\n", ver >> 22, (ver >> 12) & 0x3ff, ver & 0xfff);
	}

	printf("== step 4: vkCreateInstance (Vulkan 1.1)\n");
	VkApplicationInfo app = { 0, NULL, "hwvk_probe", 1, "mapple", 1, (1u << 22) | (1u << 12) };
	VkInstanceCreateInfo ci = { 1, NULL, 0, &app, 0, NULL, 0, NULL };
	void *inst = NULL;
	vr = vk->CreateInstance(&ci, NULL, &inst);
	printf("%s: vkCreateInstance = %d, instance %p\n", vr == 0 ? "OK" : "FAIL", vr, inst);
	if (vr == 0) {
		printf("== step 5: vkEnumeratePhysicalDevices\n");
		typedef VkResult (*PFN_EPD)(void *, uint32_t *, void **);
		PFN_EPD epd = (PFN_EPD)vk->GetInstanceProcAddr(inst, "vkEnumeratePhysicalDevices");
		uint32_t np = 0;
		vr = epd ? epd(inst, &np, NULL) : -1;
		printf("%s: vkEnumeratePhysicalDevices = %d, %u devices\n", vr == 0 && np ? "OK" : "FAIL", vr, np);
		if (vr == 0 && np)
			probe_device(vk, inst, epd);
	}
	dev_report();
	return 0;
}
