/* Motorola mt6855/mtk_mfgsys.c secgpu_gpueb_init, isolated from the
 * historical AP register diagnostics. The optional GPUFREQ path reads only its
 * vendor-assigned status words. The secure firmware heap is never mapped. */
#include "PVRGPUEBHandshake.h"
#include <pexpert/arm64/boot.h>
#include <machine/machine_routines.h>
#include <kern/clock.h>

static uint64_t gpueb_exchange_count, gpueb_exchange_ns, gpueb_exchange_max_ns;

static bool gpueb_boot_resources(struct gpueb_resources &r)
{
    const boot_args *args = (const boot_args *)PE_state.bootArgs;
    if (!args || args->topOfKernelData < 0x4000)
        return false;
    const uint64_t pa = args->topOfKernelData - 0x4000 + GPUEB_RECORD_OFFSET;
    static_assert(sizeof(r) % 4 == 0, "aligned boot record");
    /* Only the fixed, shim-owned record in the XNU boot-arguments page. */
    uint32_t words[sizeof(r) / 4];
    for (unsigned i = 0; i < sizeof(r) / 4; i++)
        words[i] = ml_phys_read_word_64(pa + i * 4);
    memcpy(&r, words, sizeof(r));
    return r.magic == GPUEB_RECORD_MAGIC;
}

/* Only the two typed initialization paths below can use these mailbox mappings. */
struct gpueb_mailbox {
    IOMemoryMap *maps[GPUEB_REG_COUNT];
    volatile uint32_t *reg[GPUEB_REG_COUNT];
};

static bool gpueb_map_mailbox(const gpueb_resources &r, gpueb_mailbox &box)
{
    for (unsigned i = 0; i < GPUEB_REG_COUNT; i++) {
        if (r.io[i] != gpueb_mailbox_address(i))
            return false;
        IOMemoryDescriptor *md =
            IOMemoryDescriptor::withPhysicalAddress(r.io[i], i == GPUEB_MBOX ? 640 : 4, kIODirectionInOut);
        if (md) {
            box.maps[i] = md->map(kIOMapInhibitCache);
            md->release();
        }
        if (!box.maps[i]) {
            IOLog("GPUEB: could not map named mailbox register %u\n", i);
            return false;
        }
        box.reg[i] = (volatile uint32_t *)box.maps[i]->getVirtualAddress();
    }
    return true;
}

template <typename Message>
static bool gpueb_exchange_init(gpueb_mailbox &box, const gpueb_channel &ch, const Message &request,
                                Message &reply, unsigned timeoutMs)
{
    const uint32_t pin = 1u << ch.pin;
    if ((*box.reg[GPUEB_SEND_STATUS] | *box.reg[GPUEB_RECV_STATUS]) & pin) {
        IOLog("GPUEB: init channel %u already busy, left intact\n", ch.pin);
        return false;
    }
    uint32_t data[sizeof(Message) / sizeof(uint32_t)];
    if (ch.words != sizeof(data) / sizeof(data[0]))
        return false;
    memcpy(data, &request, sizeof(data));
    for (unsigned i = 0; i < ch.words; i++)
        box.reg[GPUEB_MBOX][ch.tx_slot + i] = data[i];
    __builtin_arm_dsb(0xf);
    *box.reg[GPUEB_SET] = pin;
    __builtin_arm_dsb(0xf);
    const uint64_t began = mach_absolute_time();
    uint64_t deadline, spinDeadline;
    clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);
    clock_interval_to_deadline(1000, kMicrosecondScale, &spinDeadline);
    /* Power-on/off uses this same transport as initialization. Replies normally
     * arrive in microseconds: a 10-ms sleep here held the DDK power lock across
     * frame submissions. Poll briefly, then sleep for slow replies. The absolute
     * deadline bounds the entire exchange, including scheduler delays. */
    while (!(*box.reg[GPUEB_RECV_STATUS] & pin) && mach_absolute_time() < deadline) {
        if (mach_absolute_time() < spinDeadline) IODelay(10);
        else IOSleep(1);
    }
    if (!(*box.reg[GPUEB_RECV_STATUS] & pin)) {
        IOLog("GPUEB: init channel %u timed out, request %s\n", ch.pin,
              (*box.reg[GPUEB_SEND_STATUS] & pin) ? "pending" : "consumed");
        return false;
    }
    __builtin_arm_dsb(0xf);
    for (unsigned i = 0; i < ch.words; i++)
        data[i] = box.reg[GPUEB_MBOX][ch.rx_slot + i];
    memcpy(&reply, data, sizeof(reply));
    __builtin_arm_dsb(0xf);
    *box.reg[GPUEB_CLEAR] = pin;
    __builtin_arm_dsb(0xf);
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    __atomic_fetch_add(&gpueb_exchange_ns, ns, __ATOMIC_RELAXED);
    uint64_t maximum = __atomic_load_n(&gpueb_exchange_max_ns, __ATOMIC_RELAXED);
    while (ns > maximum && !__atomic_compare_exchange_n(&gpueb_exchange_max_ns, &maximum, ns,
           false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    const uint64_t count = __atomic_add_fetch(&gpueb_exchange_count, 1, __ATOMIC_RELAXED);
    if (count == 100) IOLog("GPUEB: first 100 mailbox exchanges avg %llu us max %llu us\n",
        __atomic_load_n(&gpueb_exchange_ns, __ATOMIC_RELAXED) / count / 1000,
        __atomic_load_n(&gpueb_exchange_max_ns, __ATOMIC_RELAXED) / 1000);
    return true;
}

/*
 * The GPUFREQ status page, mapped once and kept: it used to be mapped and unmapped on every read, and each mapping
 * of this page (inside an mi_mem4g hole, so inside XNU's managed range though never in its free list) printed the
 * DEVELOPMENT "physical with managed page" warning with a backtrace: ~19k a boot on devonn (8 Dec 2026).
 */
static IOMemoryMap *gpueb_freq_map;
static uint64_t gpueb_freq_map_pa;

static bool gpueb_read_frequency(const gpueb_resources &r, gpueb_frequency_status &out)
{
    IOMemoryMap *mapping = __atomic_load_n(&gpueb_freq_map, __ATOMIC_ACQUIRE);
    if (!mapping || gpueb_freq_map_pa != r.freq_base) {
        IOMemoryDescriptor *md =
            IOMemoryDescriptor::withPhysicalAddress(r.freq_base, GPUEB_FREQ_STATUS_BYTES, kIODirectionIn);
        IOMemoryMap *fresh = md ? md->createMappingInTask(
                                      kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly | kIOMapWriteCombineCache)
                                : nullptr;
        if (md)
            md->release();
        if (!fresh)
            return false;
        IOMemoryMap *expected = mapping;
        if (__atomic_compare_exchange_n(&gpueb_freq_map, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            gpueb_freq_map_pa = r.freq_base;    /* an old mapping of another base is kept: never released under a reader */
            mapping = fresh;
        } else {
            fresh->release();               /* another reader mapped it first */
            mapping = expected;
        }
    }
    const volatile uint32_t *status = (const volatile uint32_t *)mapping->getVirtualAddress();
    __builtin_arm_dsb(0xf);
    out = gpueb_sample_frequency(status);
    return out.opps > 0 && out.power_control <= 1 && out.power_count >= 0;
}
static void gpueb_log_frequency(const char *phase, const gpueb_frequency_status &s)
{
    /* The board reports OPP voltages in mV x 100 (10 uV per unit). */
    IOLog("GPUEB: GPUFREQ %s GPU-opp=%d/%d GPU-kHz=%u VGPU-10uV=%u VSRAM-GPU-10uV=%u "
          "stack-opp=%d/%d stack-kHz=%u VSTACK-10uV=%u VSRAM-stack-10uV=%u "
          "shader-present=0x%x dvfs-state=0x%x power-refs=%d\n",
          phase, s.gpu_opp, s.opps, s.khz, s.vgpu, s.gpu_vsram, s.stack_opp, s.stack_opps,
          s.stack_khz, s.vstack, s.stack_vsram, s.shader_present, s.dvfs_state, s.power_count);
}

static bool gpueb_register_freq(gpueb_mailbox &box, const gpueb_resources &r)
{
    gpueb_freq_init_message request, reply;
    static_assert(sizeof(request) == 8 * sizeof(uint32_t), "Motorola GPUFREQ mailbox ABI");
    if (!gpueb_prepare_freq_init(r, request) || !gpueb_exchange_init(box, r.freq, request, reply, 10000) ||
        reply.command != request.command) {
        IOLog("GPUEB: GPUFREQ shared-memory init failed\n");
        return false;
    }
    gpueb_frequency_status status = {};
    bool ok = gpueb_read_frequency(r, status);
    IOLog("GPUEB: GPUFREQ status opps=%d frequency=%u kHz power-control=%u power-count=%d\n", status.opps,
          status.khz, status.power_control, status.power_count);
    if (ok) gpueb_log_frequency("initial", status);
    return ok;
}

static bool gpueb_register_secure(gpueb_mailbox &box, const gpueb_resources &r, gpueb_init_message &reply)
{
    gpueb_init_message request;
    static_assert(sizeof(request) == 6 * sizeof(uint32_t), "Motorola secure-GPU mailbox ABI");
    if (!gpueb_prepare_init(r, request) || !gpueb_exchange_init(box, r.secure, request, reply, 100000))
        return false;
    bool ok = gpueb_valid_init_reply(r, reply);
    IOLog("GPUEB: secure GPU init reply cmd=%u result=%d firmware bytes=%u, %s\n", reply.command,
          (int)reply.result, reply.fw_size, ok ? "accepted" : "invalid assignment");
    return ok;
}

#include "../../../gpu/pvr/xnu/pvr_trusted.h"
extern "C" int pxk_factory_rgx_firmware(const void *, size_t);

/* Firmware callbacks and power transitions share one per-device mailbox.
 * The DDK sees this provider only after both firmware channels are ready. */
struct gpueb_trusted_device {
    gpueb_resources resources;
    gpueb_mailbox box;
    gpueb_init_message assignment;
    IOLock *lock;
    IOMemoryMap *staging, *rgx;
    uint32_t khz;
    bool selected, online, power_held, firmware_loaded, params_set, running, transport_lost;
};
static gpueb_trusted_device gpueb_td;

static void gpueb_log_power_sample(bool on, const gpueb_frequency_status &s)
{
    /* Include later render opens as well as the initial bring-up. */
    static unsigned samples[2];
    unsigned &count = samples[on ? 1 : 0];
    if (count < 4) {
        ++count;
        gpueb_log_frequency(on ? "on" : "off", s);
    }
}

static bool gpueb_power_locked(bool on)
{
    auto &dev = gpueb_td;
    gpueb_frequency_status before = {}, after = {};
    if (dev.transport_lost || !gpueb_read_frequency(dev.resources, before))
        return false;
    if (dev.power_held == on)
        return true;
    /* Match the vendor policy. Fixed-power systems require positive status
	 * before any register access and never receive a power request. */
    if (!before.power_control) {
        if (on && (!before.power_count || !before.khz))
            return false;
        dev.khz = before.khz;
        dev.power_held = on;
        gpueb_log_power_sample(on, before);
        return true;
    }
    struct freq_power_message {
        uint32_t command, target;
        int32_t value;
        uint32_t padding[5];
    };
    freq_power_message request = {6, 0, on ? 1 : 0, {}}, reply = {};
    if (!gpueb_exchange_init(dev.box, dev.resources.freq, request, reply, 10000)) {
        dev.transport_lost = true; /* consuming a timed-out reference twice is unsafe */
        return false;
    }
    if (reply.command != 6 || reply.value < 0 || !gpueb_read_frequency(dev.resources, after) ||
        (on && (!after.power_count || !after.khz))) {
        dev.transport_lost = true;
        IOLog("GPUEB: power %s unconfirmed result=%d count=%d frequency=%u\n", on ? "on" : "off", reply.value,
              after.power_count, after.khz);
        return false;
    }
    dev.power_held = on;
    dev.khz = after.khz;
    /* A successful transition is the per-frame hot path, under the DDK power
     * lock. Keep the bounded samples below; synchronous console output on every
     * transition can hold up submissions and completion processing. */
    gpueb_log_power_sample(on, after);
    return true;
}

static bool gpueb_command_locked(uint32_t cmd)
{
    auto &dev = gpueb_td;
    gpueb_init_message req = {}, reply = {};
    req.command = cmd; /* Motorola updates the shared data before the doorbell. */
    __builtin_arm_dsb(0xf);
    if (!gpueb_exchange_init(dev.box, dev.resources.secure, req, reply, 10000)) {
        dev.transport_lost = true;
        return false;
    }
    if (cmd <= 2 || reply.command != cmd || reply.result)
        IOLog("GPUEB: firmware operation %u response %u result %d\n", cmd, reply.command, (int)reply.result);
    return reply.command == cmd && !reply.result;
}

static bool gpueb_initial_opp(void)
{
    /* A diagnostic boot may select a supported working-table entry before
     * PVRKM reads the platform clock. Firmware applies its own DVFS limits and
     * voltage sequencing; no raw PLL/PMIC writes or fixed-frequency override. */
    int32_t opp = -1;
    if (!PE_parse_boot_argn("mi_pvr_opp", &opp, sizeof(opp))) return true;
    auto &dev = gpueb_td;
    gpueb_frequency_status before = {}, after = {};
    gpueb_freq_target_message request = {}, reply = {};
    if (!gpueb_read_frequency(dev.resources, before) || !gpueb_prepare_opp(before, opp, request)) {
        IOLog("GPUEB: requested OPP %d invalid for powered table of %d entries\n", opp, before.opps);
        return false;
    }
    if (!gpueb_exchange_init(dev.box, dev.resources.freq, request, reply, 10000)) {
        dev.transport_lost = true;
        return false;
    }
    if (reply.command != 7 || reply.value || !gpueb_read_frequency(dev.resources, after) ||
        after.gpu_opp < 0 || after.gpu_opp >= after.opps || !after.khz || !after.power_count ||
        after.khz > UINT32_MAX / 1000) {
        IOLog("GPUEB: normal OPP request %d unconfirmed (cmd %u result %d)\n", opp, reply.command, reply.value);
        return false;
    }
    dev.khz = after.khz;
    IOLog("GPUEB: normal OPP request %d -> actual %d, %u -> %u kHz\n", opp, after.gpu_opp, before.khz, after.khz);
    gpueb_log_frequency("committed", after);
    return true;
}

extern "C" int pvrgpu_td_image(const pxk_td_image *header, const void *firmware)
{
    auto &dev = gpueb_td;
    if (!dev.online || !header || !pxk_factory_rgx_firmware(firmware, header->image_size))
        return -1;
    IOLockLock(dev.lock);
    bool ok = false;
    if (!dev.transport_lost && !dev.running && dev.staging->getLength() >= sizeof(*header) &&
        header->image_size <= dev.staging->getLength() - sizeof(*header)) {
        auto dst = (uint8_t *)dev.staging->getVirtualAddress();
        memcpy(dst, header, sizeof(*header));
        memcpy(dst + sizeof(*header), firmware, header->image_size);
        ok = gpueb_command_locked(1);
        dev.firmware_loaded = ok;
        dev.params_set = false;
    }
    IOLockUnlock(dev.lock);
    return ok ? 0 : -1;
}

extern "C" int pvrgpu_td_params(const pxk_td_power *power)
{
    auto &dev = gpueb_td;
    if (!dev.online || !power)
        return -1;
    IOLockLock(dev.lock);
    bool ok = false;
    if (!dev.transport_lost && dev.firmware_loaded && !dev.running) {
        auto dst = (uint8_t *)dev.staging->getVirtualAddress();
        memcpy(dst + offsetof(pxk_td_image, power), power, sizeof(*power));
        ok = gpueb_command_locked(2);
        dev.params_set = ok;
    }
    IOLockUnlock(dev.lock);
    return ok ? 0 : -1;
}

extern "C" int pvrgpu_td_start(void)
{
    auto &dev = gpueb_td;
    if (!dev.online)
        return -1;
    IOLockLock(dev.lock);
    bool ok = !dev.transport_lost && dev.firmware_loaded && dev.params_set && dev.power_held &&
              (dev.running || gpueb_command_locked(3));
    if (ok)
        dev.running = true;
    IOLockUnlock(dev.lock);
    return ok ? 0 : -1;
}

/*
 * The thermal ceiling (bsd/dev/mt6855_thermal.c): gpufreq_ipi.h CMD_SET_LIMIT (5) {target 0, limiter LIMIT_THERMAL_AP
 * (2), ceiling = an OPP index (0 fastest), floor GPUPPM_KEEP_IDX (-3)}; ceiling GPUPPM_RESET_IDX (-2) lifts it. The
 * firmware's own DVFS keeps running under the ceiling. level 0: none, 1: the middle OPP, 2: the slowest. Returns the
 * OPP index set (-2 = lifted) or -1 when the firmware could not be asked.
 */
struct gpueb_limit_message {
    uint32_t command, target, limiter;
    int32_t ceiling, floor;
    uint32_t padding[3];
};

extern "C" int pvrgpu_thermal_ceiling(int level)
{
    auto &dev = gpueb_td;
    if (!dev.online)
        return -1;
    gpueb_frequency_status status = {};
    if (!gpueb_read_frequency(dev.resources, status) || status.opps <= 0)
        return -1;
    int32_t ceiling = level <= 0 ? -2 : level == 1 ? status.opps / 2 : status.opps - 1;
    gpueb_limit_message request = {5, 0, 2, ceiling, -3, {}}, reply = {};
    IOLockLock(dev.lock);
    bool ok = !dev.transport_lost && gpueb_exchange_init(dev.box, dev.resources.freq, request, reply, 10000);
    if (!ok)
        dev.transport_lost = true;
    IOLockUnlock(dev.lock);
    if (!ok || reply.command != 5) {
        IOLog("GPUEB: thermal ceiling %d not taken (reply cmd %u)\n", ceiling, reply.command);
        return -1;
    }
    IOLog("GPUEB: thermal ceiling %s (OPP %d of %d)\n", level <= 0 ? "lifted" : level == 1 ? "middle" : "slowest",
          ceiling, status.opps);
    return ceiling;
}

extern "C" int pvrgpu_td_stop(void)
{
    auto &dev = gpueb_td;
    if (!dev.online)
        return -1;
    IOLockLock(dev.lock);
    bool ok = !dev.transport_lost && (!dev.running || gpueb_command_locked(4));
    if (ok)
        dev.running = false;
    IOLockUnlock(dev.lock);
    return ok ? 0 : -1;
}

static bool gpueb_connect_driver(IOService *service, const gpueb_resources &r, const gpueb_mailbox &box,
                                 const gpueb_init_message &assignment)
{
    auto &dev = gpueb_td;
    /* Only the named IPC staging area is host writable. Never map the
	 * firmware-owned heap returned in the response. */
    IOMemoryDescriptor *md =
        IOMemoryDescriptor::withPhysicalAddress(r.staging_base, r.staging_size, kIODirectionInOut);
    dev.staging = md ? md->map(kIOMapWriteCombineCache) : nullptr;
    if (md)
        md->release();
    dev.lock = IOLockAlloc();
    if (!dev.staging || !dev.lock)
        goto fail;
    dev.resources = r;
    dev.box = box;
    dev.assignment = assignment;
    if (!gpueb_power_locked(true))
        goto fail;
    if (!gpueb_initial_opp())
        goto fail;
    dev.rgx = service->getProvider()->mapDeviceMemoryWithIndex(0);
    if (!dev.rgx || !dev.rgx->getMemoryDescriptor() || dev.rgx->getPhysicalAddress() != 0x13000000 ||
        dev.rgx->getLength() != 0x100000)
        goto fail;
    /* The vendor RGX_CR_CORE_ID is stable while powered. Publish the value
     * read from this provider's mapped bank, as on the direct power path. */
    {
        const volatile uint32_t *rgx = (const volatile uint32_t *)dev.rgx->getVirtualAddress();
        if (!rgx)
            goto fail;
        const uint64_t core = (uint64_t)rgx[RGX_CR_CORE_ID / 4 + 1] << 32 | rgx[RGX_CR_CORE_ID / 4];
        if ((core >> 48) && core != UINT64_MAX)
            service->setProperty("BVNC", core, 64);
    }
    dev.online = true;
    service->setProperty("GPUEBTrustedDriver", "ready");
    service->registerService(); /* PVRKM can now request the grant and the device registers. */
    return true;
fail:
    if (dev.power_held && !dev.transport_lost)
        (void)gpueb_power_locked(false);
    if (dev.rgx) {
        dev.rgx->release();
        dev.rgx = nullptr;
    }
    if (dev.staging) {
        dev.staging->release();
        dev.staging = nullptr;
    }
    if (dev.lock) {
        IOLockFree(dev.lock);
        dev.lock = nullptr;
    }
    return false;
}

static void gpueb_start_thread(void *arg, wait_result_t)
{
    IOService *service = (IOService *)arg;
    gpueb_resources resources;
    gpueb_mailbox box = {};
    gpueb_init_message assignment = {};
    uint32_t mode = 0;
    PE_parse_boot_argn("mi_gpueb", &mode, sizeof(mode));
    bool retained = false;
    if (!gpueb_boot_resources(resources) || !gpueb_map_mailbox(resources, box)) {
        IOLog("GPUEB: missing or invalid LK resource assignment\n");
        service->setProperty("GPUEBFirmwareHandshake", "failed");
    } else {
        bool freq = false;
        if (mode >= 2) {
            freq = gpueb_register_freq(box, resources);
            service->setProperty("GPUEBFrequencyStatus", freq ? "ready" : "unavailable");
        }
        bool secure = gpueb_register_secure(box, resources, assignment);
        service->setProperty("GPUEBFirmwareHandshake", secure ? "accepted" : "failed");
        if (mode == 3 && !service->isInactive() && freq && secure) {
            retained = gpueb_connect_driver(service, resources, box, assignment);
            if (!retained)
                service->setProperty("GPUEBTrustedDriver", "failed");
        }
    }
    if (!retained) {
        for (unsigned i = 0; i < GPUEB_REG_COUNT; i++)
            if (box.maps[i])
                box.maps[i]->release();
    }
    service->release();
}
