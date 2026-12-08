/* mapple: physmem_dmabuf.h includes <linux/dma-buf.h>. On XNU a dma-buf is the port's stand-in object
 * (pvr_xnu_dmabuf.c); the DDK only passes struct dma_buf pointers around in prototypes. */
#ifndef PVR_XNU_LINUX_DMA_BUF_H
#define PVR_XNU_LINUX_DMA_BUF_H
struct dma_buf;
struct dma_buf_attachment;
#endif
