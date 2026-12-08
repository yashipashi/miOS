// SPDX-License-Identifier: GPL-3.0-or-later
// M4a probe: drive libvulkan_pvr.dylib the way the Khronos loader does (negotiate, vk_icdGetInstanceProcAddr) and
// the way metal2vulkan does (vkGetInstanceProcAddr): create an instance, enumerate physical devices, list device
// extensions (VK_ANDROID_native_buffer must be hidden), read properties, create and destroy a device with one queue.
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	const char *lib = argc > 1 ? argv[1] : "libvulkan_pvr.dylib";
	void *h = dlopen(lib, RTLD_NOW);
	if (!h) {
		printf("FAIL: dlopen %s: %s\n", lib, dlerror());
		return 1;
	}
	VkResult (*neg)(uint32_t *) = (VkResult (*)(uint32_t *))dlsym(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
	PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
	uint32_t iface = 7;
	printf("%s: interface version %u\n", neg && neg(&iface) == VK_SUCCESS ? "OK" : "FAIL", iface);
	PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
	PFN_vkEnumerateInstanceVersion eiv = (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
	uint32_t ver = 0;
	if (eiv)
		eiv(&ver);
	printf("OK: instance version %u.%u.%u\n", VK_API_VERSION_MAJOR(ver), VK_API_VERSION_MINOR(ver), VK_API_VERSION_PATCH(ver));
	VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "icd_probe", 1, "mapple", 1, VK_API_VERSION_1_1 };
	VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
	VkInstance inst = VK_NULL_HANDLE;
	VkResult r = ci ? ci(&ici, NULL, &inst) : VK_ERROR_INITIALIZATION_FAILED;
	printf("%s: vkCreateInstance = %d\n", r == VK_SUCCESS ? "OK" : "FAIL", r);
	if (r != VK_SUCCESS)
		return 1;
	PFN_vkEnumeratePhysicalDevices epd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
	uint32_t n = 0;
	r = epd(inst, &n, NULL);
	VkPhysicalDevice pd[4];
	n = n > 4 ? 4 : n;
	if (n)
		epd(inst, &n, pd);
	printf("%s: %u physical device(s)\n", n ? "OK" : "FAIL", n);
	if (!n)
		return 1;
	PFN_vkGetPhysicalDeviceProperties gp = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
	VkPhysicalDeviceProperties p;
	gp(pd[0], &p);
	printf("OK: %s, Vulkan %u.%u.%u, vendor 0x%x device 0x%x\n", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
	       VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion), p.vendorID, p.deviceID);
	PFN_vkEnumerateDeviceExtensionProperties ede =
	    (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
	uint32_t ne = 0;
	ede(pd[0], NULL, &ne, NULL);
	VkExtensionProperties *ex = calloc(ne ? ne : 1, sizeof(*ex));
	ede(pd[0], NULL, &ne, ex);
	int native = 0;
	for (uint32_t i = 0; i < ne; i++)
		native |= !strcmp(ex[i].extensionName, "VK_ANDROID_native_buffer");
	printf("%s: %u device extensions, VK_ANDROID_native_buffer %s\n", native ? "FAIL" : "OK", ne,
	       native ? "visible" : "hidden");
	PFN_vkCreateDevice cd = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
	float prio = 1.0f;
	VkDeviceQueueCreateInfo q = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
	VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &q, 0, NULL, 0, NULL, NULL };
	VkDevice dev = VK_NULL_HANDLE;
	r = cd(pd[0], &dci, NULL, &dev);
	printf("%s: vkCreateDevice = %d\n", r == VK_SUCCESS ? "OK" : "FAIL (needs the km past connect-only)", r);
	if (r == VK_SUCCESS) {
		PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
		PFN_vkDestroyDevice dd = (PFN_vkDestroyDevice)gdpa(dev, "vkDestroyDevice");
		dd(dev, NULL);
		printf("OK: vkDestroyDevice\n");
	}
	return 0;
}
