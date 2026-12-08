/* Compile against the shipping shim parser and the driver's secure-GPU request
 * encoder. The Python harness replays the LK fields on the stock devonn DTB. */
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/PVRGPUEBHandshake.h"
extern "C" {
#include "../../loader/shim/gpueb.h"
}
#include "../../../kernel/mediatek/common/gpu/pvr/xnu/pvr_trusted.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char **argv)
{
    assert(argc == 3);
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<char> dt{std::istreambuf_iterator<char>(f), {}};
    /* Motorola's shared status prefix with distinct sentinel values, including
     * independent GPU/stack quantities and the signed reference count. */
    uint32_t status_words[28];
    for (unsigned i = 0; i < 28; ++i) status_words[i] = 100 + i;
    status_words[27] = (uint32_t)-2;
    const auto sample = gpueb_sample_frequency(status_words);
    assert(sample.gpu_opp == 100 && sample.stack_opp == 101 && sample.opps == 102 && sample.stack_opps == 103);
    assert(sample.khz == 104 && sample.stack_khz == 105 && sample.vgpu == 106 && sample.vstack == 107);
    assert(sample.gpu_vsram == 108 && sample.stack_vsram == 109 && sample.power_control == 124);
    assert(sample.dvfs_state == 125 && sample.shader_present == 126 && sample.power_count == -2);
    gpueb_frequency_status powered = {};
    powered.opps = 37; powered.power_count = 1; powered.khz = 480000;
    gpueb_freq_target_message target = {};
    static_assert(sizeof(target) == 32, "normal GPUFREQ target ABI");
    assert(gpueb_prepare_opp(powered, 0, target));
    assert(target.command == 7 && target.target == 0 && target.value == 0);
    for (auto padding : target.padding) assert(!padding);
    assert(gpueb_prepare_opp(powered, 36, target) && target.value == 36);
    assert(!gpueb_prepare_opp(powered, -1, target));
    assert(!gpueb_prepare_opp(powered, 37, target));
    assert(!gpueb_prepare_opp(powered, INT32_MAX, target));
    powered.power_count = 0;
    assert(!gpueb_prepare_opp(powered, 0, target));
    powered.power_count = 1; powered.opps = 0;
    assert(!gpueb_prepare_opp(powered, 0, target));
    gpueb_resources resources = {};
    bool ok = gpueb_resources_from_fdt(dt.data(), (uint32_t)dt.size(), &resources);
    if (*argv[2] == '0') {
        assert(!ok && !resources.magic);
        return 0;
    }
    assert(ok);
    assert(resources.region == 0x7d600000 && resources.region_size == 0x200000);
    assert(resources.freq_base == resources.region && resources.freq_size == 0x1000);
    assert(resources.staging_base == 0x7d601000 && resources.staging_size == 0x32000);
    assert(resources.freq.pin == 1 && resources.freq.tx_slot == 4 && resources.freq.rx_slot == 54);
    assert(resources.secure.pin == 9 && resources.secure.tx_slot == 44 && resources.secure.rx_slot == 77);
    /* Host CPU pages on this Moto are 16 KiB. A grant can begin or end
	 * in the middle of one. No adjacent alias can share that page. */
    assert(pxk_td_cpu_map_permitted(0x15000, 0x5000, 0x10000, 0x4000, 14));
    assert(!pxk_td_cpu_map_permitted(0x15000, 0x5000, 0x14000, 1, 14));
    assert(!pxk_td_cpu_map_permitted(0x15000, 0x5000, 0x14fff, 1, 14));
    assert(!pxk_td_cpu_map_permitted(0x15000, 0x5000, 0x1a000, 1, 14));
    assert(pxk_td_cpu_map_permitted(0x15000, 0x5000, 0x1c000, 1, 14));
    assert(!pxk_td_cpu_map_permitted(0x15000, 0x5000, UINT64_MAX, 2, 14));
    assert(!pxk_td_cpu_map_permitted(UINT64_MAX, 2, 0, 1, 14));
    assert(pxk_td_contains(0x15000, 0x5000, 0x15000, 0x5000));
    assert(!pxk_td_contains(0x15000, 0x5000, 0x15fff, 0x4002));
    assert(!pxk_td_contains(0x15000, 0x5000, 0x1a000, 1));
    assert(!pxk_td_contains(UINT64_MAX, 2, UINT64_MAX, 1));
    gpueb_freq_init_message freq = {};
    static_assert(sizeof(freq) == 8 * sizeof(uint32_t), "GPUFREQ ABI");
    assert(gpueb_prepare_freq_init(resources, freq));
    assert(freq.command == 0 && freq.target == 0 && freq.status_base == 0x7d600000 &&
           freq.debug_base == 0x7d600400 && freq.status_size == 0x400 && freq.debug_size == 0xc00);
    auto malformed = resources;
    malformed.freq_size = 0x400;
    assert(!gpueb_prepare_freq_init(malformed, freq));
    gpueb_init_message request = {};
    assert(gpueb_prepare_init(resources, request));
    assert(!request.command && !request.result && !request.fw_base && !request.fw_size);
    assert(request.ipc_base == 0x7d601000 && request.ipc_size == 0x32000);
    assert(!gpueb_valid_init_reply(resources, request));
    gpueb_init_message reply = {0, 0, 0x50000000, 0x400000, 0, 0};
    assert(gpueb_valid_init_reply(resources, reply));
    reply.result = 1;
    assert(!gpueb_valid_init_reply(resources, reply));
    reply.result = 0;
    reply.fw_base = request.ipc_base;
    assert(!gpueb_valid_init_reply(resources, reply));
    reply.fw_base = 0xfffff000;
    assert(!gpueb_valid_init_reply(resources, reply));
    resources.secure.rx_slot = 159;
    assert(!gpueb_prepare_init(resources, request));
}
