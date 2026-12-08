/*
 * MT6781: hardware JPEG encoder (MTKJPEGHW.cpp) and the AppleJPEGDriver service on top of it
 * (MTKJPEG.cpp). Encode only: MT6781 has no JPEG decoder, decode requests are refused so clients keep decoding in
 * software.
 *
 * Boot-arg mi_jpeg (MiOS Manager, MaliMetal > Acceleratori): 0 (default) = not published, 1 = published.
 */
#ifndef _IOKIT_ARM_MTKJPEG_H
#define _IOKIT_ARM_MTKJPEG_H

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>

enum { kMiOSJpegNV12 = 1, kMiOSJpegNV21 = 2, kMiOSJpegYUYV = 3 };   /* YUYV: one plane, y = the packed pixels */

struct mios_jpgenc_image {
	uint32_t format;                /* kMiOSJpegNV12 / NV21 */
	uint32_t width, height;
	const uint8_t *y, *uv;          /* kernel addresses of the planes */
	uint32_t yBytesPerRow, uvBytesPerRow;
};

struct mios_jpgenc;

/* Powers the block and allocates bounce buffers for images up to maxPixels; NULL if the hardware is unusable. */
struct mios_jpgenc *mios_jpgenc_create(size_t maxPixels);
void mios_jpgenc_destroy(struct mios_jpgenc *j);
/* One encode (synchronous, polls the block): a complete JFIF file into out. quality 0..100. Not reentrant. */
IOReturn mios_jpgenc_encode(struct mios_jpgenc *j, const struct mios_jpgenc_image *img, uint32_t quality, void *out,
    size_t outCap, size_t *outLen, uint32_t *cycles);
void mios_jpgenc_stats(struct mios_jpgenc *j, uint64_t *encodes, uint64_t *failures, uint64_t *bytes, uint64_t *cycles);

#endif /* _IOKIT_ARM_MTKJPEG_H */
