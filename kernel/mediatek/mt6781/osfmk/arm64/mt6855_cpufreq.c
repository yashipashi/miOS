/*
 * MT6855 (devonn): CPU frequency through the SoC's cpufreq-hw ("performance domains"), plus the UI boost and the
 * scheduler's big-core preference.
 *
 * Unlike MT6781 (mt6781_cpufreq.c: AP-side PLL + PMIC rail writes), MT6855's CPU DVFS belongs to the MCUPM firmware:
 * the AP only picks a row of a per-domain table, and the firmware sets the PLL, Vproc and Vsram. This is Linux's
 * drivers/cpufreq/mediatek-cpufreq-hw.c register layout, at the domains the stock DT gives (performance-domains
 * of the cpufreq-hw node, CSRAM 0x11bc00):
 *
 *   domain  base      CPUs                 rows (MHz, read from the table at boot)
 *   LL      0x11bc10  0-5 (Cortex-A55)     2000 .. 500, 31 rows
 *   big     0x11bd30  6-7 (Cortex-A78)     2200 .. 550, 19 rows
 *
 *   +0x00 + 4 n  table row n: bits 11:0 MHz (the rest is the firmware's voltage); row 0 is the fastest, a 0 word ends it
 *   +0x84        enable (LK leaves LL's on, big's 0: big then stays at 1250 MHz whatever is asked)
 *   +0x88        performance index: the row the firmware runs the domain at
 *
 * Nothing here touches a PLL or a regulator; a row the firmware does not list cannot be asked for. The tables are
 * checked (strictly falling, 300..3000 MHz) before the first write; DVFS does not start otherwise.
 *
 * Governor (every 16 ms, 100 ms when both domains idle at the floor; mt6781_cpufreq.c's policy): busy = the busiest
 * CPU of the domain since the last sample (recount idle time). >= 80 % busy: the ceiling row; else the slowest row
 * that would be <= 50 % busy; slower rows only after 3 samples in a row.
 * UI boost: every presented frame (MiOSFramebuffer SwapEnd) and touch report (MiOSHID) calls
 * mt6781_cpufreq_ui_activity(), forwarded here; for mi_cpufreqhw_boost_ms (250) after the last one both domains run
 * at their ceiling and threads at or above user-initiated priority prefer an idle A78 (sched_mios_fast_cpus = cpus
 * 6-7), as UIKit's and CoreAnimation's are. Outside a boost the preference is off, so a slow A78 never holds a UI
 * thread.
 *
 * Thermal (8 Dec 2026): with mi_therm55=1, bsd/dev/mt6855_thermal.c reads the hottest LVTS sensor (LK sets LVTS up);
 * once a second: >= 85 C one row slower for both domains, below 80 C one row back, >= 95 C (the firmware's TTJ) the
 * slowest row. Without a reading nothing changes (the MCUPM keeps its own limits either way).
 * Boot-args: mi_cpufreqhw=0 (never write the domains), 1 (governor, default), 2 (both domains at the ceiling, no
 * governor); mi_cpufreqhw_ll=MHz / mi_cpufreqhw_big=MHz ceilings (default: the fastest row);
 * mi_cpufreqhw_boost_ms=N (0: no boost).
 * sysctl kern.mios_cpufreqhw (declared in MTKSpmi.cpp): state, MHz now, busy, boosts.
 */
#if defined(ARM64_BOARD_CONFIG_MT6781)
#include <stdint.h>
#include <string.h>
#include <kern/misc_protos.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread_call.h>
#include <kern/processor.h>
#include <kern/recount.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>

extern uint64_t sched_mios_fast_cpus;                                                /* kern/sched_prim.c */

#define NROWS     32
#define REG_EN    0x84
#define REG_PERF  0x88
enum { DOM_LL, DOM_BIG, NDOM };
static const char *const kName[NDOM] = { "ll", "big" };
static const uint64_t kBase[NDOM] = { 0x11bc10, 0x11bd30 };
static const int kFirst[NDOM] = { 0, 6 }, kLast[NDOM] = { 5, 7 };

static LCK_GRP_DECLARE(mt6855_cpufreq_grp, "mt6855_cpufreq");
static LCK_MTX_DECLARE(mt6855_cpufreq_lock, &mt6855_cpufreq_grp);

static int gMode = 1;
static bool gGov;
static uint16_t gMhz[NDOM][NROWS];
static int gRows[NDOM];
static int gCap[NDOM];                  /* ceiling row (smaller = faster) */
static int gTherm[NDOM];                /* rows added to the ceiling for the temperature */
static int32_t gThermMc = INT32_MIN;
static uint64_t gThermAt, gThermrows;
extern int mt6855_therm_soc_max_mc(int32_t *out);                       /* bsd/dev/mt6855_thermal.c */
static int gIdx[NDOM];
static int gDown[NDOM];
static unsigned gBusy[NDOM];
static uint64_t gIdle[MAX_SCHED_CPUS], gWall[MAX_SCHED_CPUS];
static uint64_t gBoostAbs;
static volatile uint64_t gBoostUntil;
static volatile bool gSlowPoll, gBoosting;
static uint64_t gSignals, gBoosts, gSamples, gWrites;
static thread_call_t gCall;
static const char *gWhy = "not started";

static inline uint32_t rd(uint64_t pa) { return ml_phys_read_word_64(pa); }
static inline void wr(uint64_t pa, uint32_t v) { ml_phys_write_word_64(pa, v); }

static int
row_for_mhz(int d, unsigned mhz)
{
	/* the slowest row at or above mhz (row 0 when none is) */
	int r = 0;
	for (int i = 0; i < gRows[d]; i++) {
		if (gMhz[d][i] >= mhz) {
			r = i;
		}
	}
	return r;
}

static unsigned
domain_busy(int d)
{
	unsigned best = 0;
	uint64_t now = mach_absolute_time();
	for (int c = kFirst[d]; c <= kLast[d]; c++) {
		processor_t p = processor_array[c];
		if (p == PROCESSOR_NULL) {
			continue;
		}
		struct recount_usage usage = { 0 };
		uint64_t idle = 0;
		recount_processor_usage(&p->pr_recount, &usage, &idle);
		uint64_t dw = now - gWall[c], di = idle - gIdle[c];
		gWall[c] = now;
		gIdle[c] = idle;
		if (dw == 0 || di > dw) {
			continue;
		}
		unsigned b = (unsigned)(1000 - di * 1000 / dw);
		best = b > best ? b : best;
	}
	return best;
}

static int
eff_cap(int d)
{
	int c = gCap[d] + gTherm[d];
	return c >= gRows[d] ? gRows[d] - 1 : c;
}

static void
set_row(int d, int r)
{
	if (r < eff_cap(d)) {
		r = eff_cap(d);
	}
	if (r >= gRows[d]) {
		r = gRows[d] - 1;
	}
	if (r != gIdx[d]) {
		wr(kBase[d] + REG_PERF, (uint32_t)r);
		gIdx[d] = r;
		gWrites++;
	}
}

/* once a second: the thermal ceiling (see the top); under the lock */
static void
therm_step(uint64_t now, int32_t mc, bool have)
{
	uint64_t sec;
	nanoseconds_to_absolutetime(NSEC_PER_SEC, &sec);
	if (!have || now - gThermAt < sec) {
		return;
	}
	gThermAt = now;
	gThermMc = mc;
	for (int d = 0; d < NDOM; d++) {
		int before = gTherm[d], room = gRows[d] - 1 - gCap[d];
		if (mc >= 95000) {
			gTherm[d] = room;
		} else if (mc >= 85000 && gTherm[d] < room) {
			gTherm[d]++;
		} else if (mc < 80000 && gTherm[d] > 0) {
			gTherm[d]--;
		}
		if (gTherm[d] != before) {
			gThermrows++;
			printf("CPUFREQ-HW: %s ceiling %u MHz for %d.%d C\n", kName[d], gMhz[d][eff_cap(d)], mc / 1000, mc % 1000 / 100);
		}
	}
}

static void
gov_tick(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	bool again, slow = false;
	int32_t mc = 0;
	bool have = mt6855_therm_soc_max_mc(&mc) == 0;
	lck_mtx_lock(&mt6855_cpufreq_lock);
	if (gGov) {
		gSamples++;
		uint64_t now = mach_absolute_time();
		therm_step(now, mc, have);
		bool boost = now < gBoostUntil;
		gBoosts += boost && !gBoosting;
		if (boost != gBoosting) {
			sched_mios_fast_cpus = boost ? ((1ull << kFirst[DOM_BIG]) | (1ull << kLast[DOM_BIG])) : 0;
		}
		gBoosting = boost;
		for (int d = 0; d < NDOM; d++) {
			gBusy[d] = domain_busy(d);
			int t;
			if (boost || gBusy[d] >= 800) {
				t = eff_cap(d);
			} else {
				t = row_for_mhz(d, gMhz[d][gIdx[d]] * gBusy[d] / 500);
			}
			if (t > gIdx[d]) {              /* slower: only after 3 samples in a row */
				t = ++gDown[d] < 3 ? gIdx[d] : t;
			} else {
				gDown[d] = 0;
			}
			set_row(d, t);
		}
		slow = !boost && gIdx[DOM_LL] == gRows[DOM_LL] - 1 && gIdx[DOM_BIG] == gRows[DOM_BIG] - 1 &&
		    gBusy[DOM_LL] < 100 && gBusy[DOM_BIG] < 100;
	}
	gSlowPoll = slow;
	again = gGov;
	lck_mtx_unlock(&mt6855_cpufreq_lock);
	if (again) {
		uint64_t deadline;
		clock_interval_to_deadline(slow ? 100 : 16, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(gCall, deadline);
	}
}

/* A frame was presented or the touch screen reported (any thread, never blocks). */
void mt6855_cpufreq_ui_activity(void);
void
mt6855_cpufreq_ui_activity(void)
{
	if (!gGov || gBoostAbs == 0) {
		return;
	}
	gBoostUntil = mach_absolute_time() + gBoostAbs;
	gSignals++;
	if (!gBoosting && gSlowPoll && gCall != NULL) {
		gSlowPoll = false;
		thread_call_enter(gCall);       /* idle polling: sample now */
	}
}

static bool
read_tables(void)
{
	for (int d = 0; d < NDOM; d++) {
		gRows[d] = 0;
		for (int i = 0; i < NROWS; i++) {
			uint32_t v = rd(kBase[d] + 4 * (uint64_t)i);
			if (v == 0) {
				break;
			}
			unsigned mhz = v & 0xfff;
			if (i > 0 && mhz == gMhz[d][i - 1]) {
				break;                  /* the firmware repeats its slowest row at the end */
			}
			if (mhz < 300 || mhz > 3000 || (i > 0 && mhz >= gMhz[d][i - 1])) {
				gWhy = "table does not check";
				printf("CPUFREQ-HW: %s row %d = 0x%08x: %s\n", kName[d], i, v, gWhy);
				return false;
			}
			gMhz[d][i] = (uint16_t)mhz;
			gRows[d]++;
		}
		if (gRows[d] < 2) {
			gWhy = "no table";
			return false;
		}
	}
	return true;
}

/* Called once the SPMI master is up (MTKSpmi.cpp start(): devonn's PMIC bus, so only on MT6855). */
void mt6855_cpufreq_start(void);
void
mt6855_cpufreq_start(void)
{
	unsigned v = 1, ms = 250, cap;
	PE_parse_boot_argn("mi_cpufreqhw", &v, sizeof(v));
	gMode = (int)v;
	if (gMode == 0) {
		gWhy = "off (mi_cpufreqhw=0)";
		printf("CPUFREQ-HW: %s\n", gWhy);
		return;
	}
	lck_mtx_lock(&mt6855_cpufreq_lock);
	if (!read_tables()) {
		lck_mtx_unlock(&mt6855_cpufreq_lock);
		return;
	}
	for (int d = 0; d < NDOM; d++) {
		gCap[d] = 0;
		if (PE_parse_boot_argn(d == DOM_LL ? "mi_cpufreqhw_ll" : "mi_cpufreqhw_big", &cap, sizeof(cap))) {
			while (gCap[d] < gRows[d] - 1 && gMhz[d][gCap[d]] > cap) {
				gCap[d]++;          /* the fastest row at or below cap */
			}
		}
		if (rd(kBase[d] + REG_EN) == 0) {
			wr(kBase[d] + REG_EN, 1);
		}
		gIdx[d] = -1;
		set_row(d, gCap[d]);            /* start at the ceiling: boot and the first frames are busy */
		printf("CPUFREQ-HW: %s %d rows %u..%u MHz, ceiling %u, enable 0x%x\n", kName[d], gRows[d],
		    gMhz[d][0], gMhz[d][gRows[d] - 1], gMhz[d][gCap[d]], rd(kBase[d] + REG_EN));
	}
	PE_parse_boot_argn("mi_cpufreqhw_boost_ms", &ms, sizeof(ms));
	nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &gBoostAbs);
	if (gMode == 2) {
		gWhy = "ceiling, no governor (mi_cpufreqhw=2)";
		lck_mtx_unlock(&mt6855_cpufreq_lock);
		printf("CPUFREQ-HW: %s\n", gWhy);
		return;
	}
	gCall = thread_call_allocate_with_priority(gov_tick, NULL, THREAD_CALL_PRIORITY_KERNEL);
	gGov = gCall != NULL;
	gWhy = gGov ? "governor" : "no thread call";
	for (int d = 0; d < NDOM; d++) {
		(void)domain_busy(d);           /* baseline */
	}
	lck_mtx_unlock(&mt6855_cpufreq_lock);
	printf("CPUFREQ-HW: %s, UI boost %u ms\n", gWhy, ms);
	if (gGov) {
		uint64_t deadline;
		clock_interval_to_deadline(16, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(gCall, deadline);
	}
}

/* sysctl kern.mios_cpufreqhw (MTKSpmi.cpp) */
void mt6855_cpufreq_status(char *s, size_t len);
void
mt6855_cpufreq_status(char *s, size_t len)
{
	lck_mtx_lock(&mt6855_cpufreq_lock);
	snprintf(s, len, "%s; ll %u MHz busy %u%%; big %u MHz busy %u%%; boosted %d, boosts %llu, signals %llu, "
	    "samples %llu, writes %llu, fast 0x%llx; soc %d mC, thermal rows %d/%d (%llu changes)", gWhy,
	    gRows[DOM_LL] && gIdx[DOM_LL] >= 0 ? gMhz[DOM_LL][gIdx[DOM_LL]] : 0, gBusy[DOM_LL] / 10,
	    gRows[DOM_BIG] && gIdx[DOM_BIG] >= 0 ? gMhz[DOM_BIG][gIdx[DOM_BIG]] : 0, gBusy[DOM_BIG] / 10,
	    gBoosting, gBoosts, gSignals, gSamples, gWrites, sched_mios_fast_cpus, gThermMc, gTherm[DOM_LL], gTherm[DOM_BIG],
	    gThermrows);
	lck_mtx_unlock(&mt6855_cpufreq_lock);
}
#endif /* ARM64_BOARD_CONFIG_MT6781 */
