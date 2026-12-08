/* devonn loader-to-kernel record. All resources are derived from LK's GPUEB node.
 * The record describes the firmware mailbox and IPC staging. It never grants
 * the host access to the secure GPU firmware heap. */
#ifndef PVR_GPUEB_RESOURCES_H
#define PVR_GPUEB_RESOURCES_H
#include <stdint.h>
#define GPUEB_RECORD_OFFSET 0x3f20
#define GPUEB_RECORD_MAGIC 0x314245555047504dULL /* "MPGPUEB1" */
enum { GPUEB_MBOX, GPUEB_SET, GPUEB_CLEAR, GPUEB_SEND_STATUS, GPUEB_RECV_STATUS, GPUEB_REG_COUNT };
/* devonn mailbox registers only. A DT that points elsewhere is incompatible. */
static inline uint64_t gpueb_mailbox_address(unsigned index)
{
	switch (index) {
	case GPUEB_MBOX:
		return 0x13c5fd80;
	case GPUEB_SET:
		return 0x13c62004;
	case GPUEB_CLEAR:
		return 0x13c62074;
	case GPUEB_SEND_STATUS:
		return 0x13c62000;
	case GPUEB_RECV_STATUS:
		return 0x13c62078;
	default:
		return 0;
	}
}
struct gpueb_channel {
	uint32_t pin, tx_slot, rx_slot, words;
};
struct gpueb_resources {
	uint64_t magic, region, region_size, freq_base, freq_size, staging_base, staging_size;
	uint64_t io[GPUEB_REG_COUNT];
	struct gpueb_channel freq, secure;
};
#endif
