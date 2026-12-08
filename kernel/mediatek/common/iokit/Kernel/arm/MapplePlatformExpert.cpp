/*
 * Minimal device-tree platform expert for Redmi Note 10 Pro (sweet).
 * Uses XNU's normal platform, power-domain and nub initialization. Hardware
 * interrupt and power-management services are supplied by separate drivers.
 */
#include <pexpert/arm64/board_config.h>

#if defined(MT6781)
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <pexpert/device_tree.h>

class MapplePlatformExpert : public IODTPlatformExpert {
	OSDeclareDefaultStructors(MapplePlatformExpert);

public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void processTopLevel(IORegistryEntry *root) APPLE_KEXT_OVERRIDE;
	const char *deleteList(void) APPLE_KEXT_OVERRIDE;
	const char *excludeList(void) APPLE_KEXT_OVERRIDE;
	void getUTCTimeOfDay(clock_sec_t *secs, clock_nsec_t *nsecs) APPLE_KEXT_OVERRIDE;
	void setUTCTimeOfDay(clock_sec_t secs, clock_nsec_t nsecs) APPLE_KEXT_OVERRIDE;
	int haltRestart(unsigned int type) APPLE_KEXT_OVERRIDE;
};

extern "C" int mapple_rtc_read(uint64_t *secs);   /* MTKPwrap.cpp: the PMIC's RTC (MT6781 only) */
extern "C" void mtk_pmic_poweroff(void);      /* MTKPwrap.cpp: returns only when the phone is still on */
extern "C" void mapple_mem4g_report(void);        /* arm_vm_init.c: mp_mem4g's holes (MT6781 only) */

/* The calendar at boot from the PMIC's RTC (otherwise 1970: no TLS, every site refuses the clock). */
void
MapplePlatformExpert::getUTCTimeOfDay(clock_sec_t *secs, clock_nsec_t *nsecs)
{
	uint64_t s = 0;
	*secs = mapple_rtc_read(&s) == 0 ? (clock_sec_t)s : 0;
	*nsecs = 0;
}

/* settimeofday / timed: the kernel calendar only (RTC writes need a PMIC write path; the RTC is already UTC). */
void
MapplePlatformExpert::setUTCTimeOfDay(__unused clock_sec_t secs, __unused clock_nsec_t nsecs)
{
}

OSDefineMetaClassAndStructors(MapplePlatformExpert, IODTPlatformExpert);

#define TOPRGU_PA       0x10007000u       /* MT6781's; another SoC's ADT names its own (/chosen mapple-toprgu) */
#define WDT_SWRST       0x14
#define WDT_SWRST_KEY   0x1209

extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

/*
 * The watchdog (TOPRGU) whose software reset restarts the phone: /chosen's mapple-toprgu (mkadt.py, from the SoC
 * file's TOPRGU: the MT6855 has it at 0x1c007000), else MT6781's. Both have the mt6589 layout (WDT_SWRST at 0x14).
 * Also usb_link.c's. Read once; the device tree is there from the first instruction.
 */
extern "C" uint64_t
mapple_toprgu_pa(void)
{
	static uint64_t pa;
	if (pa == 0) {
		DTEntry e;
		void const *p = NULL;
		unsigned int sz = 0;
		uint64_t v = TOPRGU_PA;
		if (SecureDTLookupEntry(NULL, "/chosen", &e) == kSuccess &&
		    SecureDTGetProperty(e, "mapple-toprgu", &p, &sz) == kSuccess && sz == sizeof(uint64_t)) {
			__builtin_memcpy(&v, p, sizeof(v));
		}
		pa = v;
	}
	return pa;
}

/*
 * Boot-arg mp_panicfb=N (seconds, 0/absent = off): after a panic has been printed, keep it on screen for N seconds,
 * then restart into the bootloader's fastboot (START) instead of spinning forever, so a host can write the next test
 * image without anyone holding Power + Volume Down. The mode goes where Android's "reboot bootloader" puts it: the
 * watchdog's non-reset register 2 (devonn's stock DT: watchdog@1c007000 reboot-mode, offset 0x24, mask 0xf,
 * mode-bootloader 3), then the watchdog's software reset. Called from debug.c just before panic_spin_forever().
 */
#define WDT_NONRST2             0x24
#define WDT_NONRST2_BOOT_MASK   0xfu
#define WDT_NONRST2_BOOTLOADER  3u

extern "C" void mapple_panic_fastboot(void);

static vm_offset_t gMapplePanicToprgu;          /* mapped in start(): no VM calls on the panic path */

extern "C" void
mapple_panic_fastboot(void)
{
	uint32_t secs = 0;
	if (!PE_parse_boot_argn("mp_panicfb", &secs, sizeof(secs)) || secs == 0) {
		return;
	}
	if (secs > 600) {
		secs = 600;
	}
	vm_offset_t toprgu = gMapplePanicToprgu;
	if (toprgu == 0) {
		toprgu = ml_io_map((vm_offset_t)mapple_toprgu_pa(), 0x1000);       /* a panic before start(): best effort */
	}
	if (toprgu == 0) {
		return;
	}
	for (uint32_t s = 0; s < secs; s++) {
		IODelay(1000000);
	}
	volatile uint32_t *nonrst2 = (volatile uint32_t *)(toprgu + WDT_NONRST2);
	*nonrst2 = (*nonrst2 & ~WDT_NONRST2_BOOT_MASK) | WDT_NONRST2_BOOTLOADER;
	for (;;) {
		*(volatile uint32_t *)(toprgu + WDT_SWRST) = WDT_SWRST_KEY;
		IODelay(5000);
	}
}

/* Boot-arg mp_poweroff: 0 power off restarts, 1 Android's power off; 0 on a safe boot. */
static uint32_t gMapplePowerOff;

/*
 * iOS's restart (reboot(2): Settings, apps) reaches here after the shutdown notifications: the watchdog's software
 * reset, as the USB link's "reboot" does. Power off restarts too unless mp_poweroff has the PMIC cut the power, and
 * when that fails. Panics are left as they are (wdt=-1 keeps the panic on screen).
 */
int
MapplePlatformExpert::haltRestart(unsigned int type)
{
	static vm_offset_t toprgu;

	if (type == kPERestartCPU || type == kPEHaltCPU) {
		if (toprgu == 0) {
			toprgu = ml_io_map((vm_offset_t)mapple_toprgu_pa(), 0x1000);
		}
		if (type == kPEHaltCPU && gMapplePowerOff == 1) {
			mtk_pmic_poweroff();            /* returns, interrupts on, only when the power is still on */
		}
		printf("platform: %s: the watchdog's software reset\n", type == kPEHaltCPU ? "power off" : "restart");
		for (;;) {
			*(volatile uint32_t *)(toprgu + WDT_SWRST) = WDT_SWRST_KEY;
			IODelay(5000);
		}
	}
	return IODTPlatformExpert::haltRestart(type);
}

/*
 * Boot-arg mp_autoreset=N (seconds, 0/absent = off): N seconds after the platform expert starts, restart through the
 * watchdog whatever the boot is doing. With the bootloader's bootmode=fastboot UTAG that lands on START, so a test
 * boot that neither panics nor finishes (a hung userland) still hands the phone back to the host.
 */
static uint32_t gMappleAutoReset;

static void
mapple_autoreset_thread(void *, wait_result_t)
{
	IOSleep((uint64_t)gMappleAutoReset * 1000);
	printf("platform: mp_autoreset=%u: restarting\n", gMappleAutoReset);
	vm_offset_t toprgu = ml_io_map((vm_offset_t)mapple_toprgu_pa(), 0x1000);
	for (;;) {
		*(volatile uint32_t *)(toprgu + WDT_SWRST) = WDT_SWRST_KEY;
		IODelay(5000);
	}
}

extern "C" const char *PE_mapple_dt_args(void);       /* pexpert/gen/bootargs.c */

bool
MapplePlatformExpert::start(IOService *provider)
{
	IOLog("starting device-tree platform expert\n");
	if (PE_mapple_dt_args()[0] != '\0') {
		IOLog("boot-args from the ADT (used where the command line has none): %s\n", PE_mapple_dt_args());
	}
	if (!IODTPlatformExpert::start(provider)) {
		return false;
	}
	registerService();
	IOLog("platform expert registered\n");
	uint32_t record = 1;
	(void)PE_parse_boot_argn("mp_bootrec", &record, sizeof(record));
	(void)PE_parse_boot_argn("mp_poweroff", &gMapplePowerOff, sizeof(gMapplePowerOff));
	if (record == 0) {
		gMapplePowerOff = 0;
	}
	uint32_t panicfb = 0;
	if (PE_parse_boot_argn("mp_panicfb", &panicfb, sizeof(panicfb)) && panicfb != 0) {
		gMapplePanicToprgu = ml_io_map((vm_offset_t)mapple_toprgu_pa(), 0x1000);
		IOLog("platform: mp_panicfb=%u: a panic restarts into fastboot after %u s\n", panicfb, panicfb);
	}
	if (PE_parse_boot_argn("mp_autoreset", &gMappleAutoReset, sizeof(gMappleAutoReset)) && gMappleAutoReset != 0) {
		thread_t t;
		if (kernel_thread_start(mapple_autoreset_thread, NULL, &t) == KERN_SUCCESS) {
			thread_deallocate(t);
			IOLog("platform: mp_autoreset=%u: a restart in %u s\n", gMappleAutoReset, gMappleAutoReset);
		}
	}
	IOLog("platform: mp_poweroff=%u%s, watchdog at 0x%llx\n", gMapplePowerOff, record == 0 ? " (safe boot)" : "",
	    (unsigned long long)mapple_toprgu_pa());
#if defined(MT6781)
	mapple_mem4g_report();
#endif
	return true;
}

const char *
MapplePlatformExpert::deleteList(void)
{
	return "()";
}

const char *
MapplePlatformExpert::excludeList(void)
{
	return "('chosen', 'defaults', 'cpus', 'options')";
}

void
MapplePlatformExpert::processTopLevel(IORegistryEntry *root)
{
	/*
	 * The stock implementation requires an Apple NVRAM /options node.
	 * MT6781 has no NVRAM controller; publish real CPU/device nodes without
	 * inventing one. createNubs adds the topology's logical CPU/cluster IDs.
	 */
	IORegistryEntry *cpus = root->childFromPath("cpus", gIODTPlane);
	if (cpus != NULL) {
		createNubs(this, IODTFindMatchingEntries(cpus, kIODTExclusive, NULL));
		cpus->release();
	}
	createNubs(this, IODTFindMatchingEntries(root, kIODTExclusive, excludeList()));

	/*
	 * No AppleARMIO driver publishes the /arm-io children: do it here so
	 * built-in drivers (the display, AppleCLCD) can match them. The GIC
	 * nub is MappleGIC's, the SPI interrupt controller of the other nubs
	 * (the platform code still owns timer and IPIs). The nubs hang off this
	 * platform expert: IOPlatformDevice::compareName asks its provider.
	 */
	IORegistryEntry *armio = root->childFromPath("arm-io", gIODTPlane);
	if (armio != NULL) {
		createNubs(this, IODTFindMatchingEntries(armio, kIODTExclusive, NULL));
		armio->release();
	}
}

/*
 * hw.target / hw.product come from IODTPlatformExpert: the first root
 * "compatible" string and "model" (D22AP / iPhone10,3 in the ADT), which
 * is what the iPhone userland (MobileGestalt) expects.
 */
#endif /* MT6781 */
