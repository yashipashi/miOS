// SPDX-License-Identifier: GPL-3.0-or-later
// M4a: libvulkan_pvr.dylib, a Vulkan ICD over the stock PowerVR Android HAL (vulkan.mtk.so) loaded by android-compat.
// Design: M4-WSI-PLUGIN.md §1.
//
// It is usable in two ways:
//   - as a Khronos-loader ICD: vk_icdNegotiateLoaderICDInterfaceVersion / vk_icdGetInstanceProcAddr /
//     vk_icdGetPhysicalDeviceProcAddr (interface version 5). The vendor driver's dispatchable objects already start
//     with the loader-magic slot (Android's hwvulkan_dispatch_t magic 0x01CDC0DE = ICD_LOADER_MAGIC), which the
//     loader overwrites with its dispatch pointer, as Android's loader does;
//   - directly (no loader), through its exported vkGetInstanceProcAddr, as metal2vulkan's runtime takes a driver.
//
// What it adds over the HAL:
//   - the HAL is found and opened on first use (HMI -> open("vk0"));
//   - vkEnumerateInstanceVersion (the HAL exposes it through GetInstanceProcAddr(NULL));
//   - VK_ANDROID_native_buffer is hidden from vkEnumerateDeviceExtensionProperties: it is Android's private WSI
//     contract with its loader, and nothing on iOS speaks it (the M4 WSI goes through IOSurface dma-bufs).
// Environment: ACOMPAT_VULKAN_HAL (default /vendor/lib64/hw/vulkan.mtk.so, through ACOMPAT_ROOT).
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include "../../../../kernel/mediatek/common/gpu/pvr/xnu/pvr_xnu_uapi.h"
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include "acompat.h"

extern void *android_dlopen(const char *filename, int flag);
extern void *android_dlsym(void *handle, const char *symbol);
extern const char *android_dlerror(void);

#define EXPORT __attribute__((visibility("default")))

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
typedef struct {
	hw_device_t common;
	PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
	PFN_vkCreateInstance CreateInstance;
	PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
} hwvulkan_device_t;

static hwvulkan_device_t *g_hal;
static PFN_vkEnumerateDeviceExtensionProperties g_enum_device_ext;
static PFN_vkGetPhysicalDeviceExternalBufferProperties g_external_buffer;
static pthread_once_t g_shared_once = PTHREAD_ONCE_INIT;
static uint32_t g_shared_features;

static void query_shared_memory(void)
{
	const int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
	if (fd < 0) return;
	struct mapple_pvr_shared_caps caps = {0};
	int result = ioctl(fd, MAPPLE_PVR_SHARED_CAPS, &caps);
	if (result == 0 && caps.version == 1) g_shared_features = caps.features;
	close(fd);
}

static VKAPI_ATTR void VKAPI_CALL external_buffer_properties(VkPhysicalDevice physical,
    const VkPhysicalDeviceExternalBufferInfo *info, VkExternalBufferProperties *out)
{
	g_external_buffer(physical, info, out);
	pthread_once(&g_shared_once, query_shared_memory);
	/* The Android HAL leaves buffer import features empty. This port supplies
	 * the missing kernel fd/PMR path. Advertise only native buffer import, for
	 * the usages exercised by the IOSurface GPU read/write qualification. */
	const VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
	    VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
	    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
	    VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
	    VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	if ((g_shared_features & MAPPLE_PVR_SHARED_IMPORT) && info->flags == 0 &&
	    info->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT &&
	    info->usage && !(info->usage & ~usage) &&
	    (out->externalMemoryProperties.compatibleHandleTypes & info->handleType))
		out->externalMemoryProperties.externalMemoryFeatures |= VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
}

static void open_hal(void)
{
	acompat_install_crash_handler();
	acompat_install_hooks();
	const char *path = getenv("ACOMPAT_VULKAN_HAL");
	if (!path)
		path = "/vendor/lib64/hw/vulkan.mtk.so";
	char buf[1024];
	const char *p = vfs_translate(path, buf, sizeof(buf));
	void *h = android_dlopen(p, 2 /* RTLD_NOW */);
	if (!h) {
		ALOG("libvulkan_pvr: cannot load %s: %s", p, android_dlerror());
		return;
	}
	hw_module_t *hmi = android_dlsym(h, "HMI");
	hw_device_t *dev = NULL;
	if (!hmi || hmi->methods->open(hmi, "vk0", &dev) != 0 || !dev) {
		ALOG("libvulkan_pvr: the HAL in %s did not open", p);
		return;
	}
	g_hal = (hwvulkan_device_t *)dev;
	ADBG("libvulkan_pvr: %s (%s) open", hmi->name, hmi->author);
}

static hwvulkan_device_t *hal(void)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	pthread_once(&once, open_hal);
	return g_hal;
}

static VKAPI_ATTR VkResult VKAPI_CALL enum_device_ext(VkPhysicalDevice pd, const char *layer, uint32_t *count,
						      VkExtensionProperties *props)
{
	uint32_t n = 0;
	VkResult r = g_enum_device_ext(pd, layer, &n, NULL);
	if (r != VK_SUCCESS)
		return r;
	VkExtensionProperties *all = calloc(n ? n : 1, sizeof(*all));
	r = g_enum_device_ext(pd, layer, &n, all);
	uint32_t kept = 0;
	for (uint32_t i = 0; i < n; i++)
		if (strcmp(all[i].extensionName, "VK_ANDROID_native_buffer"))
			all[kept++] = all[i];
	if (!props) {
		*count = kept;
	} else {
		uint32_t c = *count < kept ? *count : kept;
		memcpy(props, all, c * sizeof(*all));
		r = c < kept ? VK_INCOMPLETE : r;
		*count = c;
	}
	free(all);
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL enum_instance_version(uint32_t *v)
{
	PFN_vkEnumerateInstanceVersion f =
	    (PFN_vkEnumerateInstanceVersion)hal()->GetInstanceProcAddr(NULL, "vkEnumerateInstanceVersion");
	if (f)
		return f(v);
	*v = VK_API_VERSION_1_1;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL enum_instance_layers(uint32_t *count, VkLayerProperties *p)
{
	(void)p;
	*count = 0;
	return VK_SUCCESS;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
	hwvulkan_device_t *d = hal();
	if (!d || !name)
		return NULL;
	if (!strcmp(name, "vkGetInstanceProcAddr"))
		return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
	if (!instance) {
		if (!strcmp(name, "vkEnumerateInstanceExtensionProperties"))
			return (PFN_vkVoidFunction)d->EnumerateInstanceExtensionProperties;
		if (!strcmp(name, "vkCreateInstance"))
			return (PFN_vkVoidFunction)d->CreateInstance;
		if (!strcmp(name, "vkEnumerateInstanceVersion"))
			return (PFN_vkVoidFunction)enum_instance_version;
		if (!strcmp(name, "vkEnumerateInstanceLayerProperties"))
			return (PFN_vkVoidFunction)enum_instance_layers;
		return NULL;
	}
	if (!strcmp(name, "vkEnumerateDeviceExtensionProperties")) {
		g_enum_device_ext = (PFN_vkEnumerateDeviceExtensionProperties)d->GetInstanceProcAddr(instance, name);
		return g_enum_device_ext ? (PFN_vkVoidFunction)enum_device_ext : NULL;
	}
	if (!strcmp(name, "vkGetPhysicalDeviceExternalBufferProperties") ||
	    !strcmp(name, "vkGetPhysicalDeviceExternalBufferPropertiesKHR")) {
		g_external_buffer = (PFN_vkGetPhysicalDeviceExternalBufferProperties)d->GetInstanceProcAddr(instance, name);
		return g_external_buffer ? (PFN_vkVoidFunction)external_buffer_properties : NULL;
	}
	return d->GetInstanceProcAddr(instance, name);
}

// ---- Khronos loader ICD interface (loader_icd_interface: version 5) ----
EXPORT VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *version)
{
	if (*version > 5)
		*version = 5;
	return *version >= 2 ? VK_SUCCESS : VK_ERROR_INCOMPATIBLE_DRIVER;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char *name)
{
	return vkGetInstanceProcAddr(instance, name);
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char *name)
{
	// physical-device commands the loader does not know: the driver's, as instance-level lookups
	return vkGetInstanceProcAddr(instance, name);
}
