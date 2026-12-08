#ifndef PVR_GPUEB_HANDSHAKE_H
#define PVR_GPUEB_HANDSHAKE_H
#include "PVRGPUEBResources.h"

struct gpueb_init_message {
	uint32_t command, result, fw_base, fw_size, ipc_base, ipc_size;
};
static inline bool gpueb_prepare_init(const struct gpueb_resources &r, struct gpueb_init_message &message)
{
	const uint64_t limit = 0x100000000ULL;
	if (r.magic != GPUEB_RECORD_MAGIC || !r.region_size || r.region < 0x40000000 || r.region >= limit ||
	    r.region_size > limit - r.region || r.staging_base < r.region || !r.staging_size ||
	    r.staging_base >= r.region + r.region_size ||
	    r.staging_size > r.region + r.region_size - r.staging_base || r.staging_size > UINT32_MAX ||
	    r.secure.words != 6 || r.secure.pin >= 32 || r.secure.tx_slot > 154 || r.secure.rx_slot > 154 ||
	    r.secure.rx_slot < r.secure.tx_slot + r.secure.words)
		return false;
	message = {0, 0, 0, 0, (uint32_t)r.staging_base, (uint32_t)r.staging_size};
	return true;
}
static inline bool gpueb_valid_init_reply(const struct gpueb_resources &r,
					  const struct gpueb_init_message &reply)
{
	uint64_t end = (uint64_t)reply.fw_base + reply.fw_size;
	return reply.command == 0 && reply.result == 0 && reply.fw_base != 0 && reply.fw_size != 0 &&
	       !(reply.fw_base & 4095) && !(reply.fw_size & 4095) && end <= 0x100000000ULL &&
	       (end <= r.region || reply.fw_base >= r.region + r.region_size);
}
/* gpufreq_v2.h GPUFREQ_STATUS_MEM_SZ and gpufreq_ipi.h CMD_INIT_SHARED_MEM. */
enum { GPUEB_FREQ_STATUS_BYTES = 0x400 };
/* The live prefix of Motorola gpufreq_ipi.h::gpufreq_shared_status, in
 * 32-bit words. Its separate CMD_GET_DEBUG_OPP_INFO result is not live. */
struct gpueb_frequency_status {
	int32_t gpu_opp, stack_opp, opps, stack_opps;
	uint32_t khz, stack_khz, vgpu, vstack, gpu_vsram, stack_vsram;
	uint32_t power_control, dvfs_state, shader_present;
	int32_t power_count;
};

static inline gpueb_frequency_status gpueb_sample_frequency(const volatile uint32_t *words)
{
	static_assert(28 * sizeof(uint32_t) <= GPUEB_FREQ_STATUS_BYTES, "GPUFREQ status prefix");
	return { (int32_t)words[0], (int32_t)words[1], (int32_t)words[2], (int32_t)words[3],
	         words[4], words[5], words[6], words[7], words[8], words[9],
	         words[24], words[25], words[26], (int32_t)words[27] };
}

/* gpufreq_ipi.h CMD_COMMIT: normal, limiter-constrained DVFS, not the debug
 * FIX_TARGET_OPPIDX or custom voltage/frequency interfaces. */
struct gpueb_freq_target_message {
	uint32_t command, target;
	int32_t value;
	uint32_t padding[5];
};
static inline bool gpueb_prepare_opp(const gpueb_frequency_status &status, int32_t opp,
				    gpueb_freq_target_message &request)
{
	if (status.opps <= 0 || opp < 0 || opp >= status.opps || status.power_count <= 0 || !status.khz)
		return false;
	request = {7, 0, opp, {}};
	return true;
}

struct gpueb_freq_init_message {
	uint32_t command, target;
	uint64_t status_base, debug_base;
	uint32_t status_size, debug_size;
};
static inline bool gpueb_prepare_freq_init(const gpueb_resources &r, gpueb_freq_init_message &request)
{
	if (r.magic != GPUEB_RECORD_MAGIC || !r.region_size || r.region > UINT32_MAX ||
	    r.region_size > 0x100000000ULL - r.region || r.freq_base < r.region ||
	    r.freq_base >= r.region + r.region_size || r.freq_size <= GPUEB_FREQ_STATUS_BYTES ||
	    r.freq_size > r.region + r.region_size - r.freq_base || r.freq_size > UINT32_MAX ||
	    r.freq.words != 8 || r.freq.pin >= 32 || r.freq.tx_slot > 152 || r.freq.rx_slot > 152 ||
	    r.freq.rx_slot < r.freq.tx_slot + r.freq.words)
		return false;
	request = {0,
		   0,
		   r.freq_base,
		   r.freq_base + GPUEB_FREQ_STATUS_BYTES,
		   GPUEB_FREQ_STATUS_BYTES,
		   (uint32_t)r.freq_size - GPUEB_FREQ_STATUS_BYTES};
	return true;
}
#endif
