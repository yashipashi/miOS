// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MAPPLE_NATIVE_IMAGE_H
#define MAPPLE_NATIVE_IMAGE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Android's 40-byte AHardwareBuffer_Desc ABI. Input stride is ignored by allocate.
struct acompat_image_desc {
    uint32_t width, height, layers, format;
    uint64_t usage;
    uint32_t stride, reserved0;
    uint64_t reserved1;
};
// Borrow a retained native surface fd for this call. Real gralloc must consume
// exactly its primary image allocation and return exactly expected_stride.
// The successful AHardwareBuffer owns a duplicated fd; release it with the NDK
// release entry point. Returns negative Linux errno on an unsupported form.
int acompat_native_image_from_fd(int fd, uint64_t bytes, uint32_t expected_stride,
                                const struct acompat_image_desc *description, void **out);
// Diagnostic counts: live C objects, created, released, native release failures.
void acompat_native_image_counts(uint64_t out[4]);

#ifdef __cplusplus
}
#endif
#endif
