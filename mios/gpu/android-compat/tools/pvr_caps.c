// SPDX-License-Identifier: GPL-3.0-or-later
// Device capability dump for metal2vulkan planning: everything the stock PowerVR Vulkan driver reports about the
// physical device, without creating a device (works with the km in connect-only mode, mi_pvrkm=2).
//   - device extensions with spec versions;
//   - VkPhysicalDeviceProperties (all limits, sparse properties) and VkPhysicalDeviceFeatures;
//   - vkGetPhysicalDeviceProperties2 / Features2 with every core-1.1 struct and every extension struct the driver
//     advertises chained in (the driver is Vulkan 1.1.170, so the Vulkan11/12/13 aggregate structs do not exist;
//     the individual core-1.1 and extension structs carry the same fields);
//   - memory types/heaps and queue families.
// Every line starts with "CAPS " so it can be cut out of the phone's log:
//   grep '^\[[0-9]*\] CAPS ' LOG | sed 's/^\[[0-9]*\] CAPS //' > pvr-device-caps.txt
// The printers are generated from vulkan_core.h by tools/gen_caps.py (tools/pvr_caps_gen.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#define P(...) do { fprintf(o, "CAPS "); fprintf(o, __VA_ARGS__); fprintf(o, "\n"); } while (0)

#include "pvr_caps_gen.h"

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name)
{
	for (uint32_t i = 0; i < n; i++)
		if (!strcmp(e[i].extensionName, name))
			return 1;
	return 0;
}

void pvr_dump_caps(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd)
{
	FILE *o = stdout;
	PFN_vkEnumerateDeviceExtensionProperties edep =
	    (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
	PFN_vkGetPhysicalDeviceProperties gpdp = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
	PFN_vkGetPhysicalDeviceFeatures gpdf = (PFN_vkGetPhysicalDeviceFeatures)gipa(inst, "vkGetPhysicalDeviceFeatures");
	PFN_vkGetPhysicalDeviceProperties2 gpdp2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
	PFN_vkGetPhysicalDeviceFeatures2 gpdf2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
	if (!gpdp2)
		gpdp2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2KHR");
	if (!gpdf2)
		gpdf2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2KHR");

	P("== PowerVR device capabilities (hwvk_probe, stock vulkan.mtk.so 1.15@6133110)");
	uint32_t ne = 0;
	VkExtensionProperties *ext = NULL;
	if (edep && edep(pd, NULL, &ne, NULL) == VK_SUCCESS) {
		ext = calloc(ne ? ne : 1, sizeof(*ext));
		edep(pd, NULL, &ne, ext);
	}
	P("device extensions: %u", ne);
	for (uint32_t i = 0; i < ne; i++)
		P("ext %s %u", ext[i].extensionName, ext[i].specVersion);

	VkPhysicalDeviceProperties props;
	memset(&props, 0, sizeof(props));
	gpdp(pd, &props);
	P("VkPhysicalDeviceProperties.apiVersion = %u.%u.%u", VK_API_VERSION_MAJOR(props.apiVersion),
	  VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion));
	P("VkPhysicalDeviceProperties.driverVersion = 0x%x", props.driverVersion);
	P("VkPhysicalDeviceProperties.vendorID = 0x%x", props.vendorID);
	P("VkPhysicalDeviceProperties.deviceID = 0x%x", props.deviceID);
	P("VkPhysicalDeviceProperties.deviceType = %d", (int)props.deviceType);
	P("VkPhysicalDeviceProperties.deviceName = %s", props.deviceName);
	print_VkPhysicalDeviceLimits(o, &props.limits);
	print_VkPhysicalDeviceSparseProperties(o, &props.sparseProperties);

	VkPhysicalDeviceFeatures feat;
	memset(&feat, 0, sizeof(feat));
	gpdf(pd, &feat);
	print_VkPhysicalDeviceFeatures(o, &feat);

	// chained structs: core 1.1 ones always, extension ones when the extension is advertised
	unsigned nstructs = sizeof(caps_structs) / sizeof(caps_structs[0]);
	void **mem = calloc(nstructs, sizeof(void *));
	VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, NULL };
	VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, NULL };
	for (unsigned i = 0; i < nstructs; i++) {
		const struct caps_struct *c = &caps_structs[i];
		if (c->ext && !has_ext(ext, ne, c->ext)) {
			P("%s: not chained (%s not advertised)", c->name, c->ext);
			continue;
		}
		VkBaseOutStructure *s = calloc(1, c->size);
		s->sType = c->stype;
		if (c->grp == 'P') {
			s->pNext = p2.pNext;
			p2.pNext = s;
		} else {
			s->pNext = f2.pNext;
			f2.pNext = s;
		}
		mem[i] = s;
	}
	if (gpdp2)
		gpdp2(pd, &p2);
	else
		P("vkGetPhysicalDeviceProperties2: not available");
	if (gpdf2)
		gpdf2(pd, &f2);
	else
		P("vkGetPhysicalDeviceFeatures2: not available");
	for (unsigned i = 0; i < nstructs; i++)
		if (mem[i])
			caps_structs[i].print(o, mem[i]);

	PFN_vkGetPhysicalDeviceMemoryProperties gmp =
	    (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
	VkPhysicalDeviceMemoryProperties mp;
	memset(&mp, 0, sizeof(mp));
	gmp(pd, &mp);
	for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
		P("memoryHeap %u: size %llu flags 0x%x", i, (unsigned long long)mp.memoryHeaps[i].size, mp.memoryHeaps[i].flags);
	for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
		P("memoryType %u: flags 0x%x heap %u", i, mp.memoryTypes[i].propertyFlags, mp.memoryTypes[i].heapIndex);
	PFN_vkGetPhysicalDeviceQueueFamilyProperties gqf =
	    (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
	uint32_t nq = 0;
	gqf(pd, &nq, NULL);
	VkQueueFamilyProperties *q = calloc(nq ? nq : 1, sizeof(*q));
	gqf(pd, &nq, q);
	for (uint32_t i = 0; i < nq; i++)
		P("queueFamily %u: flags 0x%x count %u timestampValidBits %u granularity %ux%ux%u", i, q[i].queueFlags,
		  q[i].queueCount, q[i].timestampValidBits, q[i].minImageTransferGranularity.width,
		  q[i].minImageTransferGranularity.height, q[i].minImageTransferGranularity.depth);
	P("== end of capabilities");
	for (unsigned i = 0; i < nstructs; i++)
		free(mem[i]);
	free(mem);
	free(q);
	free(ext);
	fflush(o);
}
