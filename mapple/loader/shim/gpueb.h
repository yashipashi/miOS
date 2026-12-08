#pragma once
#include "PVRGPUEBResources.h"

/* Inspect the firmware-provided DT only. On failure the output is invalid. */
int gpueb_resources_from_fdt(const void *tree, uint32_t available, struct gpueb_resources *out);
