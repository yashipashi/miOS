/*
 * The sensor hub on the MT6855's SCP (devonn): a RISC-V tinysys core whose image LK loads into its SRAM and leaves in
 * reset. Android's scp.ko releases it through ATF (SMC MTK_SIP_TINYSYS_SCP_CONTROL, op RESET_RELEASE, because the DT
 * asks for secure_dump); messages go through four mtk_mbox mailboxes, one fixed slot and doorbell bit per IPI; the
 * sensors speak MediaTek's "sensors-2.0" sensorhub protocol: small control/notify messages with a CRC-8 over their
 * first four bytes, and the samples in rings in the scp_share DRAM that LK reserves. What comes out goes to
 * iokit/Kernel/arm/hid/MiOSSPU.cpp as the MT6781 hub's records (struct sh_record, its units), so the HID services
 * and everything iOS sees stay as they are. mtk_scp.c hands over to this file when the ADT says the SoC is the MT6855.
 *
 * Facts from Motorola's MT6855 kernel (drivers/misc/mediatek/scp/rv, sensor/2.0/sensorhub, soc/mediatek/mtk-mbox.c),
 * the stock DT (scp@1c700000) and the stock scp.ko/sensorhub.ko; worked out in mios/research/mt6855-scp-sensorhub.md.
 * Read on the phone (8 Dec 2026, before any of this ran): SRAM starts 03c0006f (a jump: the image is there), core0's
 * PC and DRAM_RESV are 0 (held in reset), every mailbox idle.
 *
 * mi_sensor_steps (as on the MT6781): 0 leaves the SCP alone, 1 only logs its state, 2 starts it and does the
 * handshake (READY both ways, the rings, the time, the sensor list), 3 and up publish the HID services and run the
 * sensors they ask for.
 */
#if defined(ARM64_BOARD_CONFIG_MT6781)
#include <stdbool.h>
#include <stdint.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/systm.h>
#include "mtk_scp_hub.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern bool mios_pa_in_hole(uint64_t pa);                                     /* osfmk/arm64/arm_vm_init.c */
extern void mios_spu_start(uint32_t steps);                                   /* MiOSSPU.cpp */
extern void mios_spu_record(const struct sh_record *r, uint64_t ticks);       /* MiOSSPU.cpp */
extern void mios_spu_tick(void);                                              /* MiOSSPU.cpp */
extern kern_return_t thread_terminate(thread_t thread);

bool mt6855_scp_detect(void);
void mt6855_scp_start(uint32_t steps);
void mt6855_scp_sensor_set(uint8_t type, uint32_t period_us, uint32_t latency_us);
void mt6855_scp_sensor_rearm(uint8_t type);

/* ---- registers (stock DT scp@1c700000) ---- */
#define SCP_SRAM        0x1c400000u
#define SCP_CFG         0x1c724000u
#define SCP_CORE0       0x1c730000u     /* +0 RSTN_CLR, +4 RSTN_SET, +0x44/0x48 DRAM_RESV, +0x70 STATUS, +0x80 PC */
#define SCP_MBOX(n)     (0x1c7fb000u + 0x1000u * (n))
#define MBOX_SET        0x100           /* ours to it: write 1 << pin; reads busy pins */
#define MBOX_CLR        0x10c           /* its to us: pending pins, written back to take them */
#define SCP_TO_SPM      0x94            /* cfg: 1 after every message taken, 0xff once READY came */
#define INFRACFG_AO     0x10001000u
#define INFRA_IRQ_SET   0xb14           /* awake handshake: 0xA0 | bit 0 lock, bit 1 unlock (scp_awake.c) */
#define INFRA_IRQ_CLR   0xb18
#define SMC_SCP_CONTROL 0xC2000528u
#define SCP_OP_RESET_RELEASE 3

/* the IPIs' slots (mbox_setup_pin_table over the DT's send/recv tables; is64d) */
#define MB_READY        1
#define PIN_READY       12
#define SLOT_READY      0x60
#define MB_SENS         3
#define PIN_CTRL_OUT    7               /* IPI 29, 16 words at 0x38 */
#define SLOT_CTRL_OUT   0x38
#define PIN_NOTIFY_OUT  15              /* IPI 31, 7 words at 0x78 */
#define SLOT_NOTIFY_OUT 0x78
#define PIN_ACK_IN      26              /* IPI 30, 2 words at 0xd0 */
#define SLOT_ACK_IN     0xd0
#define PIN_NOTIFY_IN   27              /* IPI 32, 7 words at 0xd8 */
#define SLOT_NOTIFY_IN  0xd8
#define SRAM_IMAGE      0x100000u       /* READY's word: the DT's scp_sramSize */
#define MB_SLEEP        2               /* IPI 5 IPI_OUT_C_SLEEP_0 {arg1, arg2} out, its ack (one word) in */
#define PIN_SLEEP_OUT   1
#define SLOT_SLEEP_OUT  0x08
#define PIN_SLEEP_ACK   12
#define SLOT_SLEEP_ACK  0x60
#define SCP_SLEEP_OFF   0               /* scp_dvfs.h: the core never sleeps (nothing here wakes it: no SPM) */

/* ---- the scp_share rings (scp_mem_tbl packed in id order from the reservation, secure dump 0x280000 first) ---- */
#define SHARE_PA        0x8f000000ull
#define MAP_FROM        0x8f2ca000ull   /* the first ring's page ... */
#define MAP_LEN         0x4ad000u       /* ... to past the last */
static const struct {
	uint8_t payload;                /* share_mem_payload_type */
	uint32_t pa, size, item;
	const char *name;
} rings[] = {
	{ 0, 0x8f2ca700u, 0x100000u, 36, "data" },
	{ 1, 0x8f763700u, 0x10000u, 76, "super" },
	{ 2, 0x8f773700u, 0x1000u, 40, "list" },
	{ 3, 0x8f774700u, 0x2000u, 4040, "debug" },
	{ 4, 0x8f776700u, 0x100u, 64, "custom-w" },
	{ 5, 0x8f776800u, 0x100u, 64, "custom-r" },
};
#define RING_DATA       0
#define RING_LIST       2
#define RING_HDR        16              /* {rp, wp, buffer_size, item_size} */

/* sensors-2.0 commands (sensor_comm.h) */
enum { CTRL_DISABLE = 0, CTRL_ENABLE = 1, CTRL_FLUSH = 2, CTRL_UNMASK = 9, CTRL_TIMESYNC = 10, CTRL_SHARE_MEMORY = 11 };
enum { NOTIFY_DATA = 0, NOTIFY_FULL = 1, NOTIFY_READY = 4, NOTIFY_LIST = 5 };
#define TYPES           64

static uint32_t steps;
static volatile uint8_t *cfg, *core0, *mbox[4], *infra, *share, *sram;
static bool ready, hub_ready, ack_got, sleep_acked;
static uint32_t sleep_ack;
static uint8_t ack[8], seq;
static uint32_t gain[TYPES];
static uint32_t said, notifies, records, by_type[TYPES], bad;
static uint64_t hz;
static LCK_GRP_DECLARE(scp55_grp, "mi_scp55");
static LCK_SPIN_DECLARE(want55_lock, &scp55_grp);
static struct {
	uint32_t period_us, latency_us;
	bool dirty;
} want[TYPES];

static inline uint32_t
rd(volatile uint8_t *b, uint32_t off)
{
	return *(volatile uint32_t *)(b + off);
}

static inline void
wr(volatile uint8_t *b, uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(b + off) = v;
	__builtin_arm_dsb(0xf);
}

static volatile uint8_t *
ring_at(unsigned i)
{
	return share + (rings[i].pa - MAP_FROM);
}

/* CRC-8, poly 0x8C reflected, init 0 (tiny_crc8.c), over the message's first four bytes */
static uint8_t
crc8(const uint8_t *p, unsigned n)
{
	uint8_t crc = 0;

	while (n--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++) {
			crc = (crc & 1) ? (uint8_t)((crc >> 1) ^ 0x8c) : (uint8_t)(crc >> 1);
		}
	}
	return crc;
}

static uint64_t
smc(uint64_t fn, uint64_t a1)
{
	register uint64_t x0 __asm__("x0") = fn;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = 0;
	register uint64_t x3 __asm__("x3") = 0;
	__asm__ volatile ("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "x4", "x5", "x6", "x7", "x8", "x9",
	    "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	return x0;
}

static void
pause_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

/*
 * Keep it awake around a send: 0xA0 | (1 << which) to INFRA_IRQ_SET, wait while it takes it, then always clear
 * (scp_awake.c), as Linux's IPI layer does around every send. Without it the core, asleep in WFI, never takes a doorbell
 * (devonn, 8 Dec 2026: one control message answered, the next never taken). mi_scp55_awake=0 leaves it out.
 */
static uint32_t use_awake = 1;

static bool
awake(unsigned which)
{
	uint32_t v = 0;
	bool ok = false;

	if (!use_awake) {
		return true;
	}
	wr(infra, INFRA_IRQ_SET, 0xa0u | (1u << which));
	for (int i = 0; i < 10000; i++) {
		v = rd(infra, INFRA_IRQ_SET);
		if ((v & 0xa0u) != 0xa0u || (v & (1u << which)) == 0) {
			ok = (v & 0xa0u) == 0xa0u;
			break;
		}
		delay(10);
	}
	wr(infra, INFRA_IRQ_CLR, 0xa0u | (1u << which));
	if (!ok && said++ < 10) {
		printf("scp55: awake %s not taken (%#x)\n", which ? "unlock" : "lock", v);
	}
	return ok;
}

/* words into the pin's slot, then its doorbell; false while the pin is still busy */
static bool
send_on(unsigned m, unsigned pin, uint32_t slot, const void *data, uint32_t len)
{
	volatile uint8_t *mb = mbox[m];
	const uint8_t *p = data;
	bool ok = false;

	(void)awake(0);
	if ((rd(mb, MBOX_SET) & (1u << pin)) == 0) {
		for (uint32_t i = 0; i < (len + 3) / 4; i++) {
			uint32_t w = 0;
			for (uint32_t j = 0; j < 4 && 4 * i + j < len; j++) {
				w |= (uint32_t)p[4 * i + j] << (8 * j);
			}
			*(volatile uint32_t *)(mb + slot + 4 * i) = w;
		}
		__builtin_arm_dsb(0xf);
		wr(mb, MBOX_SET, 1u << pin);
		ok = true;
	}
	(void)awake(1);
	return ok;
}

static bool
send(unsigned pin, uint32_t slot, const void *data, uint32_t len)
{
	return send_on(MB_SENS, pin, slot, data, len);
}

static void
copy_in(volatile uint8_t *mb, uint32_t slot, uint8_t *out, uint32_t len)
{
	for (uint32_t i = 0; i < len / 4; i++) {
		uint32_t w = rd(mb, slot + 4 * i);
		out[4 * i] = (uint8_t)w;
		out[4 * i + 1] = (uint8_t)(w >> 8);
		out[4 * i + 2] = (uint8_t)(w >> 16);
		out[4 * i + 3] = (uint8_t)(w >> 24);
	}
}

static inline uint32_t
get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void
put64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++) {
		p[i] = (uint8_t)(v >> (8 * i));
	}
}

/* The list ring's items {type, pad3, gain, name[16], vendor[16]}: the gains, said once. */
static void
read_list(uint32_t wp)
{
	volatile uint8_t *r = ring_at(RING_LIST);
	uint32_t rp = rd(r, 0), size = rd(r, 8), item = rd(r, 12);

	if (item != 40 || size == 0 || wp > size) {
		printf("scp55: list ring rp %u wp %u size %u item %u: not usable\n", rp, wp, size, item);
		return;
	}
	while (rp != wp) {
		uint8_t it[40];
		for (uint32_t i = 0; i < 40; i++) {
			it[i] = r[RING_HDR + rp + i];
		}
		char name[17], vendor[17];
		for (int i = 0; i < 16; i++) {
			name[i] = (char)(it[8 + i] >= 32 && it[8 + i] < 127 ? it[8 + i] : (it[8 + i] ? '?' : 0));
			vendor[i] = (char)(it[24 + i] >= 32 && it[24 + i] < 127 ? it[24 + i] : (it[24 + i] ? '?' : 0));
		}
		name[16] = vendor[16] = 0;
		if (it[0] < TYPES) {
			gain[it[0]] = get32(it + 4);
		}
		printf("scp55: sensor type %u gain %u \"%s\" (%s)\n", it[0], get32(it + 4), name, vendor);
		rp = (rp + 40) % size;
	}
	wr(r, 0, rp);
}

/*
 * The data ring up to wp: {type, action, accuracy, pad, i64 scp_ns, i32 value[6]} records, as the MT6781 hub's
 * (sh_record) in its units: acceleration in mm/s^2 (x1000 m/s^2), rotation in rad/s x 7505747 (sensors-1.0's).
 */
static void
drain(uint32_t wp)
{
	volatile uint8_t *r = ring_at(RING_DATA);
	uint32_t rp = rd(r, 0), size = rd(r, 8);
	uint64_t now = mach_absolute_time();

	if (size == 0 || wp >= size || wp % 36) {
		if (bad++ < 8) {
			printf("scp55: data wp %u not usable (rp %u size %u)\n", wp, rp, size);
		}
		return;
	}
	while (rp != wp) {
		uint8_t it[36];
		struct sh_record s;
		for (uint32_t i = 0; i < 36; i++) {
			it[i] = r[RING_HDR + rp + i];
		}
		rp = (rp + 36) % size;
		records++;
		s.type = it[0];
		s.action = it[1];
		s.scp_ns = (uint64_t)get32(it + 4) | (uint64_t)get32(it + 8) << 32;
		for (int i = 0; i < 8; i++) {
			s.d[i] = i < 6 ? (int32_t)get32(it + 12 + 4 * i) : 0;
		}
		if (s.type < TYPES) {
			by_type[s.type]++;
		}
		uint32_t g = s.type < TYPES && gain[s.type] ? gain[s.type] : 0;
		if (s.type == SH_ACCEL && g) {
			for (int i = 0; i < 3; i++) {
				s.d[i] = (int32_t)((int64_t)s.d[i] * 1000 / g);
			}
		} else if (s.type == SH_GYRO && g) {
			for (int i = 0; i < 3; i++) {
				s.d[i] = (int32_t)((int64_t)s.d[i] * 7505747 / g);
			}
		} else if ((s.type == SH_MAG || s.type == SH_PRESSURE) && g) {
			for (int i = 0; i < 3; i++) {
				s.d[i] = (int32_t)((int64_t)s.d[i] * 100 / g);    /* uT / hPa x100, as MiOSSPU takes them */
			}
		} else if (s.type == SH_LIGHT && g) {
			s.d[0] = (int32_t)((int64_t)s.d[0] / g);              /* lux */
		} else if (s.type == SH_PROX) {
			/*
			 * sensors-2.0 proximity (I, mios/research/mt6855-scp-sensorhub.md): value[0] the near/far state (0 =
			 * near), value[1] the raw count; MiOSSPU takes MT6781's {raw, oneshot}. First records are logged.
			 */
			int32_t st = s.d[0];
			s.d[0] = s.d[1];
			s.d[1] = st;
		}
		if (records <= 3 || (records % 2000) == 0 || (s.type < TYPES && by_type[s.type] <= 3 && s.type != SH_ACCEL)) {
			printf("scp55: record %u: type %u action %u values %d %d %d (gain %u)\n", records, it[0], it[1],
			    (int32_t)get32(it + 12), (int32_t)get32(it + 16), (int32_t)get32(it + 20), g);
		}
		if (steps >= 3) {
			mios_spu_record(&s, now);
		}
	}
	wr(r, 0, rp);
}

static void
take_notify(const uint8_t n[28])
{
	if (n[4] != crc8(n, 4)) {
		if (bad++ < 8) {
			printf("scp55: notify crc %#x, want %#x\n", n[4], crc8(n, 4));
		}
		return;
	}
	if (notifies++ < 6) {
		printf("scp55: notify type %u cmd %u len %u: %#x %#x %#x\n", n[1], n[2], n[3], get32(n + 8), get32(n + 12),
		    get32(n + 16));
	}
	switch (n[2]) {
	case NOTIFY_READY:
		hub_ready = true;
		break;
	case NOTIFY_LIST:
		read_list(get32(n + 8));
		break;
	case NOTIFY_DATA:
	case NOTIFY_FULL:
		drain(get32(n + 8));
		break;
	}
}

/* Everything pending on the mailboxes; true if something was. */
static bool
pump(void)
{
	bool any = false;

	for (unsigned m = 0; m < 4; m++) {
		uint32_t pending = rd(mbox[m], MBOX_CLR);
		if (pending == 0) {
			continue;
		}
		any = true;
		if (m == MB_READY && (pending & (1u << PIN_READY))) {
			uint32_t v = rd(mbox[m], SLOT_READY);
			printf("scp55: READY, SRAM image %#x%s\n", v, v == SRAM_IMAGE ? "" : " (not 0x100000)");
			ready = true;
		}
		if (m == MB_SLEEP && (pending & (1u << PIN_SLEEP_ACK))) {
			sleep_ack = rd(mbox[m], SLOT_SLEEP_ACK);
			sleep_acked = true;
		}
		if (m == MB_SENS && (pending & (1u << PIN_ACK_IN))) {
			copy_in(mbox[m], SLOT_ACK_IN, ack, 8);
			ack_got = true;
		}
		if (m == MB_SENS && (pending & (1u << PIN_NOTIFY_IN))) {
			uint8_t n[28];
			copy_in(mbox[m], SLOT_NOTIFY_IN, n, 28);
			wr(mbox[m], MBOX_CLR, 1u << PIN_NOTIFY_IN);
			pending &= ~(1u << PIN_NOTIFY_IN);
			take_notify(n);
		}
		uint32_t other = pending & ~((m == MB_READY ? 1u << PIN_READY : 0) | (m == MB_SENS ? 1u << PIN_ACK_IN : 0) |
		    (m == MB_SLEEP ? 1u << PIN_SLEEP_ACK : 0));
		if (other && said++ < 40) {
			printf("scp55: mbox%u pins %#x (not ours): %08x %08x %08x %08x\n", m, other, rd(mbox[m], 0),
			    rd(mbox[m], 4), rd(mbox[m], 8), rd(mbox[m], 12));
		}
		if (pending) {
			wr(mbox[m], MBOX_CLR, pending);
		}
		wr(cfg, SCP_TO_SPM, 1);
	}
	return any;
}

static bool
wait_for(volatile bool *flag, uint32_t ms)
{
	for (uint32_t t = 0; !*flag && t < ms; t += 2) {
		while (pump() && !*flag) {
		}
		if (!*flag) {
			pause_ms(2);
		}
	}
	return *flag;
}

/* a control message {seq, type, cmd, len, crc8, pad3, data} and its ack {seq, type, cmd, ret, crc8}; 10 tries */
static bool
ctrl(uint8_t type, uint8_t cmd, const uint8_t *data, uint8_t len)
{
	uint8_t m[64] = { 0 };
	int8_t ret = -1;

	for (int attempt = 0; attempt < 10; attempt++) {
		m[0] = ++seq;
		m[1] = type;
		m[2] = cmd;
		m[3] = len;
		for (uint8_t i = 0; i < len && 8u + i < sizeof(m); i++) {
			m[8 + i] = data[i];
		}
		m[4] = crc8(m, 4);
		ack_got = false;
		bool sent = false;
		for (int i = 0; i < 100 && !(sent = send(PIN_CTRL_OUT, SLOT_CTRL_OUT, m, 8u + len)); i++) {
			pause_ms(1);
		}
		uint64_t t0 = mach_absolute_time(), ns;
		bool got = sent && wait_for(&ack_got, 2000);
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		if (said++ < 40) {
			printf("scp55: control seq %u type %u cmd %u: %s, ack %s after %llu ms (%02x%02x%02x%02x%02x), "
			    "doorbells %#x, pending %#x\n", m[0], type, cmd, sent ? "sent" : "pin busy", got ? "in" : "none",
			    ns / 1000000, ack[0], ack[1], ack[2], ack[3], ack[4], rd(mbox[MB_SENS], MBOX_SET),
			    rd(mbox[MB_SENS], MBOX_CLR));
		}
		if (got && ack[0] == m[0] && ack[1] == type && ack[2] == cmd && ack[4] == crc8(ack, 4)) {
			ret = (int8_t)ack[3];
			if (ret >= 0) {
				return true;
			}
			break;
		}
	}
	printf("scp55: control type %u cmd %u: %s (ack %02x%02x%02x%02x%02x)\n", type, cmd, ret < 0 && ack_got ?
	    "refused" : "no answer", ack[0], ack[1], ack[2], ack[3], ack[4]);
	return false;
}

static bool
notify_out(uint8_t type, uint8_t cmd)
{
	uint8_t n[28] = { 0 };

	n[1] = type;
	n[2] = cmd;
	n[4] = crc8(n, 4);
	return send(PIN_NOTIFY_OUT, SLOT_NOTIFY_OUT, n, sizeof(n));
}

static void
timesync(void)
{
	uint8_t d[16];
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	put64(d, ns);
	put64(d + 8, __builtin_arm_rsr64("CNTVCT_EL0"));
	(void)ctrl(0, CTRL_TIMESYNC, d, sizeof(d));
}

/* the rings' headers, then their addresses in two messages of at most four */
static bool
share_rings(void)
{
	for (unsigned i = 0; i < sizeof(rings) / sizeof(rings[0]); i++) {
		volatile uint8_t *r = ring_at(i);
		wr(r, 0, 0);
		wr(r, 4, 0);
		wr(r, 12, rings[i].item);
		wr(r, 8, (rings[i].size - RING_HDR) / rings[i].item * rings[i].item);
	}
	/*
	 * sensor_comm_share_mem is __packed with its entries' alignment on their type, not the member: the count at 0, then
	 * {u8 type, pad3, u32 base} at 1 + 8 i (the hub reads the base at 5 + 8 i, and asserts it is not 0:
	 * share_memory.c:537 in its log, the hub dead, when it was given at 8 + 8 i).
	 */
	for (unsigned first = 0; first < 6; first += 4) {
		uint8_t d[36] = { 0 };
		unsigned n = 0;
		for (unsigned i = first; i < 6 && n < 4; i++, n++) {
			uint8_t *e = d + 1 + 8 * n;
			e[0] = rings[i].payload;
			e[4] = (uint8_t)rings[i].pa;
			e[5] = (uint8_t)(rings[i].pa >> 8);
			e[6] = (uint8_t)(rings[i].pa >> 16);
			e[7] = (uint8_t)(rings[i].pa >> 24);
		}
		d[0] = (uint8_t)n;
		if (!ctrl(0, CTRL_SHARE_MEMORY, d, sizeof(d))) {
			return false;
		}
	}
	printf("scp55: rings given\n");
	return true;
}

static void
apply_wanted(void)
{
	for (unsigned t = 0; t < TYPES; t++) {
		lck_spin_lock(&want55_lock);
		bool dirty = want[t].dirty;
		uint32_t p = want[t].period_us, l = want[t].latency_us;
		want[t].dirty = false;
		lck_spin_unlock(&want55_lock);
		if (!dirty) {
			continue;
		}
		if (p == 0) {
			printf("scp55: type %u off: %d\n", t, ctrl((uint8_t)t, CTRL_DISABLE, NULL, 0));
		} else {
			uint8_t d[16];
			put64(d, (uint64_t)p * 1000);
			put64(d + 8, (uint64_t)l * 1000);
			bool ok = ctrl((uint8_t)t, CTRL_ENABLE, d, sizeof(d));
			printf("scp55: type %u every %u us (latency %u us): %s\n", t, p, l, ok ? "on" : "REFUSED");
		}
	}
}

static void
state(const char *when)
{
	printf("scp55: %s: core0 rstn %#x/%#x, status %#x, PC %#x then %#x, DRAM %#x+%#x, SRAM %08x %08x, "
	    "to SPM %#x, infra irq %#x\n", when, rd(core0, 0), rd(core0, 4), rd(core0, 0x70), rd(core0, 0x80),
	    rd(core0, 0x80), rd(core0, 0x44), rd(core0, 0x48), rd(sram, 0), rd(sram, 4), rd(cfg, SCP_TO_SPM),
	    rd(infra, INFRA_IRQ_SET));
}

static void
worker(__unused void *arg, __unused wait_result_t w)
{
	state("at boot");
	wr(infra, INFRA_IRQ_CLR, 0xa3);         /* nothing of ours pending (an earlier kernel's may be) */
	if (steps < 2) {
		goto out;
	}
	if (steps >= 3) {
		mios_spu_start(steps);
	}
	if (rd(core0, 0x80) == 0 && rd(core0, 0x44) == 0) {
		uint64_t r = smc(SMC_SCP_CONTROL, SCP_OP_RESET_RELEASE);
		printf("scp55: reset released through ATF: %#llx\n", r);
	}
	if (!wait_for(&ready, 30000)) {
		state("no READY in 30 s");
		goto out;
	}
	{
		/*
		 * The awake lock at once, held for good: left alone it sleeps in WFI (PC after a wfi at 0x2f326, STATUS 3) and
		 * our doorbells wake it only sometimes (nothing here runs the SPM that does on Android).
		 */
		uint32_t v = 0;
		int i;
		wr(infra, INFRA_IRQ_SET, 0xa1);
		for (i = 0; i < 200000; i++) {
			v = rd(infra, INFRA_IRQ_SET);
			if ((v & 1) == 0) {
				break;
			}
			delay(10);
		}
		printf("scp55: awake lock %s after %d us (%#x)\n", (v & 1) == 0 ? "taken" : "NOT taken", i * 10, v);
		wr(infra, INFRA_IRQ_CLR, 0xa1);
	}
	/*
	 * Its sleep off, while it is awake: after the first control message it went to sleep (STATUS 3, the PC still) and
	 * never took another, as nothing here (no SPM firmware) wakes it on a mailbox doorbell.
	 */
	{
		uint32_t mode = SCP_SLEEP_OFF;
		(void)PE_parse_boot_argn("mi_scp55_sleep", &mode, sizeof(mode));
		uint32_t d[2] = { mode, 0 };
		if (mode != 99) {
			bool sent = send_on(MB_SLEEP, PIN_SLEEP_OUT, SLOT_SLEEP_OUT, d, sizeof(d));
			printf("scp55: sleep mode %u: %s, ack %s %#x\n", mode, sent ? "sent" : "pin busy",
			    sent && wait_for(&sleep_acked, 500) ? "in" : "none", sleep_ack);
		}
	}
	wr(cfg, SCP_TO_SPM, 0xff);
	state("READY");
	/* the host's READY, then the hub's (Android resets the SCP when that does not come in 5 s) */
	for (int i = 0; i < 100 && !notify_out(0, NOTIFY_READY); i++) {
		pause_ms(1);
	}
	if (!wait_for(&hub_ready, 5000)) {
		state("no sensor READY in 5 s");
		goto out;
	}
	printf("scp55: sensor hub ready\n");
	{
		uint32_t probe = 0;
		(void)PE_parse_boot_argn("mi_scp55_probe", &probe, sizeof(probe));
		for (uint32_t i = 0; i < probe; i++) {
			timesync();     /* harmless: does a second message get through at all? */
			pause_ms(300);
		}
	}
	if (!share_rings()) {
		goto out;
	}
	timesync();
	(void)ctrl(0, CTRL_UNMASK, NULL, 0);
	/*
	 * The sensor list (gains, names): the hub fills the list ring only when asked, with a LIST notify of type 0 and no
	 * payload; its LIST notify back carries the ring's write position (sensors-2.0 sensor_list.c
	 * sensor_list_seq_get_list). Without it no gain is known and values pass through unscaled (seen 8 Dec 2026).
	 */
	{
		bool have = false;
		for (int i = 0; i < 100 && !notify_out(0, NOTIFY_LIST); i++) {
			pause_ms(1);
		}
		for (int i = 0; i < 300 && !have; i++) {
			while (pump()) {
			}
			for (unsigned t = 0; t < TYPES && !have; t++) {
				have = gain[t] != 0;
			}
			if (!have) {
				pause_ms(1);
			}
		}
		printf("scp55: sensor list %s\n", have ? "read" : "NOT answered in 300 ms (values unscaled)");
	}
	uint64_t last_sync = __builtin_arm_rsr64("CNTVCT_EL0"), last_tick = last_sync, up = last_sync;
	uint32_t said_records = 0;
	for (;;) {
		while (pump()) {
		}
		apply_wanted();
		uint64_t now = __builtin_arm_rsr64("CNTVCT_EL0");
		if (now - last_sync > 10 * hz) {
			last_sync = now;
			timesync();
		}
		if (now - last_tick > hz) {
			last_tick = now;
			if (steps >= 3) {
				mios_spu_tick();
			}
			uint32_t secs = (uint32_t)((now - up) / hz);
			if ((secs < 20 || secs % 60 == 0) && records != said_records) {
				said_records = records;
				printf("scp55: %u s: %u notifications, %u records (accel %u, gyro %u), data ring rp %u wp %u, PC %#x\n",
				    secs, notifies, records, by_type[SH_ACCEL], by_type[SH_GYRO], rd(ring_at(RING_DATA), 0),
				    rd(ring_at(RING_DATA), 4), rd(core0, 0x80));
			}
		}
		pause_ms(2);
	}
out:
	thread_terminate(current_thread());
}

bool
mt6855_scp_detect(void)
{
	static int v = -1;

	if (v < 0) {
		DTEntry e;
		void const *p = NULL;
		unsigned int sz = 0;
		v = (SecureDTLookupEntry(NULL, "/arm-io/wlan", &e) == kSuccess &&
		    SecureDTGetProperty(e, "connsys", &p, &sz) == kSuccess && sz >= 6 &&
		    strncmp((const char *)p, "mt6855", 6) == 0) ? 1 : 0;
	}
	return v == 1;
}

void
mt6855_scp_start(uint32_t s)
{
	thread_t t;

	steps = s;
	hz = __builtin_arm_rsr64("CNTFRQ_EL0");
	(void)PE_parse_boot_argn("mi_scp55_awake", &use_awake, sizeof(use_awake));
	printf("scp55: MT6855 sensor hub, mi_sensor_steps=%u\n", steps);
	if (steps == 0) {
		return;
	}
	if (!mios_pa_in_hole(SHARE_PA) || !mios_pa_in_hole(SHARE_PA + 0x8a0000 - 1)) {
		printf("scp55: scp_share %#llx is not outside XNU's memory: left alone\n", SHARE_PA);
		return;
	}
	cfg = (volatile uint8_t *)ml_io_map(SCP_CFG, 0x1000);
	core0 = (volatile uint8_t *)ml_io_map(SCP_CORE0, 0x1000);
	infra = (volatile uint8_t *)ml_io_map(INFRACFG_AO, 0x1000);
	for (unsigned m = 0; m < 4; m++) {
		mbox[m] = (volatile uint8_t *)ml_io_map(SCP_MBOX(m), 0x1000);
	}
	share = (volatile uint8_t *)ml_io_map(MAP_FROM, MAP_LEN);
	sram = (volatile uint8_t *)ml_io_map(SCP_SRAM, 0x1000);
	if (!cfg || !core0 || !infra || !mbox[3] || !share || !sram) {
		printf("scp55: mapping failed\n");
		return;
	}
	if (kernel_thread_start(worker, NULL, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
	}
}

void
mt6855_scp_sensor_set(uint8_t type, uint32_t period_us, uint32_t latency_us)
{
	if (type >= TYPES || steps < 3) {
		return;
	}
	period_us = sh_period(type, period_us);
	lck_spin_lock(&want55_lock);
	if (want[type].period_us != period_us || want[type].latency_us != latency_us) {
		want[type].period_us = period_us;
		want[type].latency_us = latency_us;
		want[type].dirty = true;
	}
	lck_spin_unlock(&want55_lock);
}

void
mt6855_scp_sensor_rearm(uint8_t type)
{
	if (type >= TYPES) {
		return;
	}
	lck_spin_lock(&want55_lock);
	want[type].dirty = want[type].period_us != 0;
	lck_spin_unlock(&want55_lock);
}

#endif /* ARM64_BOARD_CONFIG_MT6781 */
