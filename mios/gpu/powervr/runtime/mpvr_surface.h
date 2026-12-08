// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <IOSurface/IOSurfaceRef.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MPVRRenderer MPVRRenderer;
// Supply the trusted driver library shipped with the application.
MPVRRenderer *mpvr_renderer_open(const char *driver, uint32_t physical_device_index);
void mpvr_renderer_close(MPVRRenderer *renderer);

// The callback borrows the completed GPU readback, BGRA8, for the duration of the call.
// Each row has width * 4 pixel bytes; stride may include padding.
typedef bool (*MPVRReadback)(void *context, const uint8_t *bytes, size_t stride);
bool mpvr_clear_readback(const MPVRRenderer *renderer, uint32_t width, uint32_t height,
                         uint32_t rgba, void *context, MPVRReadback consume);

// A precompiled Metal kernel with one read/write uint buffer at slot 0. Each dispatch
// starts one thread per word. The caller's words are replaced only after GPU completion.
typedef struct MPVRCompute MPVRCompute;
MPVRCompute *mpvr_compute_open(const MPVRRenderer *renderer, const uint8_t *metallib,
                               size_t length, const char *entry);
bool mpvr_compute_words(const MPVRCompute *compute, uint32_t *words, size_t count);
void mpvr_compute_close(MPVRCompute *compute);

// Writes the completed GPU render to a nonplanar, CPU-writable 32BGRA IOSurface.
// rgba is 0xRRGGBBAA. This staging copy does not import the surface into Vulkan.
bool mpvr_clear_to_surface(const MPVRRenderer *renderer, IOSurfaceRef surface, uint32_t rgba);

#ifdef __cplusplus
}
#endif
