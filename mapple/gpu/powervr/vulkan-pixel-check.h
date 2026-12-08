#ifndef MAPPLE_VULKAN_PIXEL_CHECK_H
#define MAPPLE_VULKAN_PIXEL_CHECK_H
#include <stddef.h>
#include <stdint.h>

enum { MPVR_PIXEL_WIDTH = 64, MPVR_PIXEL_HEIGHT = 32 };
/* On success, optionally copy the completed GPU's RGBA8 attachment to output. */
int mpvr_verify_triangle(const char *driver, uint32_t vendor, uint8_t *output, size_t output_size);
#endif
