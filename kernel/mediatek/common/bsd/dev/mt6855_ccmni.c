/*
 * MT6855 (devonn) modem data path: DPMAIF v3 (the MD's packet DMA) and pdp_ip0, the BSD interface iOS routes over.
 * Compiled as part of mt6855_ccci.c (#include at its end).
 *
 * Linux: eccci hif/ccci_hif_dpmaif_v3.c + dpmaif_drv_v3.c + dpmaif_bat_v3.c (MotorolaMobilityLLC kernel-mtk, reference
 * only, written from scratch; register offsets and masks were taken from dpmaif_reg_v3.h by compiling it on the host).
 * CCMNI on this phone is not a CCCI channel: it is DPMAIF, a descriptor engine in shared DRAM.
 *
 *   DL (MD -> AP): we give the MD receive buffers through the BAT (8-byte entries: buffer address), it fills them and
 *     reports each packet in the PIT (16-byte entries: a "msg" entry with the CCMNI channel, then "pd" entries with
 *     the BAT id, the data address and length). A second, fragment BAT (128-byte buffers) carries the tails of
 *     packets longer than a BAT buffer. We release PIT entries (PIT_ADD) and give buffers back (BAT_ADD).
 *   UL (AP -> MD): per packet a "msg" DRB (length, CCMNI channel) and a "pd" DRB (buffer address, length) in the DRB
 *     ring selected by the modem's LHIF request. Ring its descriptor doorbell for four words.
 *
 * Registers: AO_UL 0x10014000, AO_DL 0x10014400, PD (UL 0x1022d000, DL +0x100, MISC +0x400, AO_DL/UL/MISC SRAM
 * +0xc00/+0xd00/+0xe00), clocks in infracfg_ao (CG clear 0xa8 bit 3 CLDMA_BCLK, 0xc4 bit 26 DPMAIF_MAIN, 0xe4 bit 17
 * DPMAIF 26M). At boot the packet engine starts before the modem CPU is released.
 * The MD watch thread polls ccmni_poll every 1 ms while data flows. One RX ring and four TX rings.
 *
 * pdp_ip0: IFT_CELLULAR, IFNET_FAMILY_CELLULAR, point-to-point raw IPv4/IPv6 (no link header), demux by IP version,
 * like if_ipsec. Address and default route from "md data up ADDR" (the bearer's address from AT+CGPADDR).
 * "md data ping ADDR" sends ICMP echoes straight into DPMAIF (bypassing the IP stack) to test the path alone.
 */
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/kpi_mbuf.h>
#include <sys/kpi_socket.h>
#include <net/if.h>
#include <net/if_var.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
#include <net/kpi_protocol.h>
#include <net/route.h>
#include <net/bpf.h>
#include <netinet/in.h>
#include <netinet/in_var.h>
#include <netinet/ip.h>
#include <arm/caches_internal.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>

extern ppnum_t pmap_find_phys(pmap_t pmap, addr64_t va);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define DP_AO_PA        0x10014000ull   /* AO_UL; AO_DL +0x400 */
#define DP_PD_PA        0x1022c000ull   /* PD_MD_MISC; PD_UL +0x1000, SRAM +0x2000 */
#define INFRA_AO_PA     0x10001000ull

/* devonn factory geometry: dl_bat_entry_size in its device tree, two PIT
 * entries per receive buffer, and the v3 driver's uplink descriptor count. */
#define BAT_N           8192
#define FRG_N           BAT_N
#define PIT_N           (2 * BAT_N)
#define DRB_N           2048
#define TX_QUEUES       4
#define PKT_BUF         MD_RX_PACKET_BUFFER            /* DPMAIF_HW_BAT_PKTBUF */
#define FRG_BUF         128             /* DPMAIF_HW_FRG_PKTBUF */
#define TX_BUF          2048
#define DP_MTU          1500

#define OFF_PIT         0
#define OFF_BAT         (OFF_PIT + PIT_N * 16)
#define OFF_FRG         (OFF_BAT + BAT_N * 8)
#define OFF_DRB         (OFF_FRG + FRG_N * 8)
#define TABLE_BYTES     (OFF_DRB + TX_QUEUES * DRB_N * 8)
/* Each DMA buffer fits in a single physical page. Only descriptor rings need
 * contiguous backing across pages. A 4 KiB slot holds a 3584-byte packet. */
#define RX_STRIDE       4096u
#define POOL_FRG        (BAT_N * RX_STRIDE)
#define POOL_TX         (POOL_FRG + FRG_N * FRG_BUF)
#define POOL_BYTES      (POOL_TX + TX_QUEUES * (DRB_N / 2) * TX_BUF)

static struct {
	vm_offset_t ao, pd;             /* mapped register windows */
	vm_offset_t mem;                /* contiguous descriptor tables */
	vm_offset_t pool;               /* wired, page-aligned packets */
	uint64_t mem_pa;
	bool started;
	uint32_t pit_rd;
	uint32_t bat_wr, frg_wr;
	uint8_t bat_done[BAT_N], frg_done[FRG_N];
	uint32_t drb_wr[TX_QUEUES];
	uint8_t tx_queue[21]; /* CCMNI0 through CCMNI20, default to normal traffic */
	/* the packet being assembled from pd entries */
	uint8_t *pkt;
	uint32_t pkt_len;
	int chan;
	bool drop;
	uint64_t rx_pkts, rx_bytes, tx_pkts, tx_bytes, rx_drop, tx_full, rx_chan_other;
	uint64_t last_traffic;
	uint32_t shown, serviced_ul, serviced_dl;
	uint64_t busy_acks, ul_done, ul_notready, ul_power_wait;
	ifnet_t ifp;
	uint32_t addr;                  /* network order */
} dp;

static LCK_GRP_DECLARE(dp_grp, "mp_dpmaif");
static LCK_MTX_DECLARE(dp_lock, &dp_grp);
static LCK_MTX_DECLARE(pdp_config_lock, &dp_grp);

/* These references identify the actual objects across address and route reuse. */
static struct {
	uint64_t generation;
	ifaddr_t ifaddr;
	bool owns_address;
	struct rtentry *route;
} pdp_config;

/* in_control calls this driver's address ioctl on the requesting thread.
 * The configuration lock serializes our requests; other callers pass through. */
static struct {
	thread_t thread;
	uint32_t address;
	ifaddr_t ifaddr;
	bool created;
} pdp_address_io;

/* register windows: AO_UL/AO_DL in dp.ao, the PD blocks in dp.pd */
#define AO_UL(o)        (dp.ao + (o))
#define AO_DL(o)        (dp.ao + 0x400 + (o))
#define PD_UL(o)        (dp.pd + 0x1000 + (o))
#define PD_DL(o)        (dp.pd + 0x1100 + (o))
#define PD_MISC(o)      (dp.pd + 0x1400 + (o))
#define DL_SRAM(o)      (dp.pd + 0x1c00 + (o))  /* "AO_DL" registers kept in the PD SRAM on v3 */
#define UL_SRAM(o)      (dp.pd + 0x1d00 + (o))
#define MISC_SRAM(o)    (dp.pd + 0x1e00 + (o))

static inline uint32_t
rr(vm_offset_t a)
{
	return *(volatile uint32_t *)a;
}

static inline void
ww(vm_offset_t a, uint32_t v)
{
	*(volatile uint32_t *)a = v;
	__builtin_arm_dsb(0xf);
}

static inline void
rmw(vm_offset_t a, uint32_t clr, uint32_t set)
{
	ww(a, (rr(a) & ~clr) | set);
}

static bool
wait_clear(vm_offset_t a, uint32_t bit)
{
	for (int i = 0; i < 100000; i++) {
		if (!(rr(a) & bit)) {
			return true;
		}
		delay(1);
	}
	printf("MD: DPMAIF: register %llx bit %08x stuck\n", (uint64_t)a, bit);
	return false;
}

/* the "add" registers: wait for not-ready to clear, write, wait again */
static bool
add_reg(vm_offset_t a, uint32_t v)
{
	if (!wait_clear(a, 1u << 31)) {
		return false;
	}
	ww(a, v | (1u << 31));
	return wait_clear(a, 1u << 31);
}

static inline uint64_t
mpa(uint32_t off)
{
	return dp.mem_pa + off;
}

static inline uint8_t *
mva(uint32_t off)
{
	return (uint8_t *)(dp.mem + off);
}

static uint64_t
dp_buffer_pa(uint32_t offset)
{
	vm_offset_t va = dp.pool + offset;
	return ptoa_64(pmap_find_phys(kernel_pmap, va)) + (va & PAGE_MASK);
}

static void
dp_hw_init(void)
{
	/* clocks: CLDMA_BCLK, DPMAIF_MAIN, DPMAIF 26M (infracfg_ao CG clear registers), then Linux's infra_ao 0x208 bit 15 */
	ml_phys_write_word_64(INFRA_AO_PA + 0xa8, 1u << 3);
	ml_phys_write_word_64(INFRA_AO_PA + 0xc4, 1u << 26);
	ml_phys_write_word_64(INFRA_AO_PA + 0xe4, 1u << 17);
	ml_phys_write_word_64(INFRA_AO_PA + 0x208, ml_phys_read_word_64(INFRA_AO_PA + 0x208) | (1u << 15));
	/* INFRA_DPMAIF_CTRL_REG: IP busy, no MD->AP wakeup event */
	uint32_t v = ml_phys_read_word_64(INFRA_AO_PA + 0xc00);
	ml_phys_write_word_64(INFRA_AO_PA + 0xc00, (v | (3u << 12)) & ~(1u << 13));
	printf("MD: DPMAIF: CG sta %08x %08x %08x, coda version %08x\n", ml_phys_read_word_64(INFRA_AO_PA + 0xac),
	    ml_phys_read_word_64(INFRA_AO_PA + 0xc8), ml_phys_read_word_64(INFRA_AO_PA + 0xe8), rr(PD_MISC(0x6c)));

	/* drv3_dpmaif_common_hw_init: SRAM clear, CG, bus remap, L1 interrupt mask, power flag */
	rmw(PD_MISC(0x94), 0, 1);
	(void)wait_clear(PD_MISC(0x94), 1);
	ww(PD_MISC(0x68), 0x7f);
	uint64_t md = 0xd0000000ull, pa;
	uint32_t sz;
	if (tag_find("md_bank0_base", &pa, &sz) && sz >= 4) {
		md = rd32pa(pa) | (sz >= 8 ? (uint64_t)rd32pa(pa + 4) << 32 : 0);
	}
	static const uint32_t regs[8] = { 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28 };
	static const uint32_t en[8] = { 0x100401, 0x100401, 0x100401, 0x100401, 0x100401, 0x1, 0, 0 };
	uint64_t t = md;
	for (int i = 0; i < 8; i++, t += 0x2000000ull * 3) {
		uint32_t r = (uint32_t)(((t >> 24) & 0x3FE) + (((t + 0x2000000) >> 14) & (0x3FEu << 10)) +
		    (((t + 0x4000000) >> 4) & (0x3FEu << 20)));
		ww(MISC_SRAM(regs[i]), r | en[i]);
	}
	ww(AO_UL(0x8c), (1u << 9) | (1u << 10) | (1u << 15) | (1u << 16));
	ww(PD_DL(0xa8), 0xff);

	/* Factory v3 L2 event masks. The AP interrupt controller leaves the
	 * unregistered line disabled. The modem watch thread services events. */
	const uint32_t ul_events = (0x1fu << 20) | (0x1fu << 15) | (0x1fu << 10) | 0x1fu;
	const uint32_t dl_events = (1u << 6) | (1u << 1) | 1u;
	ww(PD_MISC(0x00), 0xffffffff);
	ww(AO_UL(0x84), ul_events);
	ww(AO_UL(0x88), ~ul_events);
	ww(PD_MISC(0x50), 0xffffffff);
	ww(AO_UL(0x94), dl_events);
	ww(AO_UL(0x98), ~dl_events);
	ww(PD_MISC(0x60), 0xffffffff);
	ww(AO_UL(0x9c), 1);

	/* dpmaif_rx_hw_init (queue 0) */
	rmw(DL_SRAM(0x00), 0xff00, (64 / 16) << 8);             /* BAT remain min size */
	rmw(DL_SRAM(0x00), 0xffff0000, 1u << 16);               /* packets per BAT buffer */
	rmw(DL_SRAM(0x0c), 3u << 22, 1u << 23);                 /* 64-byte packet alignment */
	ww(DL_SRAM(0x04), 3 * 1024 + 8);                        /* MTU */
	rmw(DL_SRAM(0x08), 0xff000000, 124u << 24);             /* PIT check number */
	rmw(DL_SRAM(0x00), 0xff, 64);                           /* check RB PIT number */
	rmw(PD_DL(0x0c), 0, 1u << 22);                          /* BAT cache */
	rmw(DL_SRAM(0x0c), 0, 1u << 13);                        /* PIT burst */
	ww(PD_DL(0x28), (uint32_t)mpa(OFF_PIT));
	rmw(PD_DL(0x2c), 0xff000000, (uint32_t)((mpa(OFF_PIT) >> 8) & 0xff000000));
	rmw(PD_DL(0x2c), 0x3ffff, PIT_N);
	rmw(PD_DL(0x34), 0, 1);                                 /* PIT enable */
	(void)add_reg(PD_DL(0x20), 1);                          /* PIT init: all settings */

	/* ccci_dpmaif_bat_hw_init_v3: normal BAT, then the fragment BAT */
	rmw(DL_SRAM(0x08), 0x1ff00, (PKT_BUF / 128) << 8);
	rmw(DL_SRAM(0x08), 0xff, 0);
	rmw(DL_SRAM(0x0c), 0x3f0000, 62u << 16);
	ww(PD_DL(0x08), (uint32_t)mpa(OFF_BAT));
	rmw(PD_DL(0x0c), 0xff000000, (uint32_t)((mpa(OFF_BAT) >> 8) & 0xff000000));
	rmw(PD_DL(0x0c), 0xffff, BAT_N);
	rmw(PD_DL(0x0c), 1u << 16, 0);
	(void)add_reg(PD_DL(0x00), 1);
	rmw(DL_SRAM(0x10), 0, 1u << 28);                        /* fragment BAT feature */
	rmw(DL_SRAM(0x10), 0xff00, (FRG_BUF / 128) << 8);
	rmw(DL_SRAM(0x10), 0xff, 62);
	ww(PD_DL(0x08), (uint32_t)mpa(OFF_FRG));
	rmw(PD_DL(0x0c), 0xff000000, (uint32_t)((mpa(OFF_FRG) >> 8) & 0xff000000));
	rmw(PD_DL(0x0c), 0xffff, FRG_N);
	rmw(PD_DL(0x0c), 1u << 16, 0);
	(void)add_reg(PD_DL(0x00), 0x10000 | 1);

	/* ccci_dpmaif_bat_start_v3: hand over all but one entry of each, enable both */
	(void)add_reg(PD_DL(0x04), 0x10000 | (FRG_N - 1));
	(void)add_reg(PD_DL(0x04), BAT_N - 1);
	rmw(PD_DL(0x0c), 0, 1u << 16);
	(void)add_reg(PD_DL(0x00), 0x10000);
	rmw(PD_DL(0x0c), 0, 1u << 16);
	(void)add_reg(PD_DL(0x00), 0);

	/* devonn's factory v3 driver enables four independent uplink rings. */
	for (unsigned q = 0; q < TX_QUEUES; q++) {
		uint64_t base = mpa(OFF_DRB + q * DRB_N * 8);
		uint32_t reg = 0x10 + q * 0x10;
		ww(UL_SRAM(reg), (uint32_t)base);
		rmw(UL_SRAM(reg + 4), 0xff00ffff, ((uint32_t)(base >> 32) << 24) | (DRB_N * 2));
		rmw(AO_UL(0x1c), 0, (1u << q) | (1u << (q + 8)));
	}

	/* drv3_dpmaif_hw_init_done + clear_ip_busy */
	rmw(PD_MISC(0x90), 0, 1);
	(void)wait_clear(PD_MISC(0x90), 1);
	ww(AO_UL(0x00), 1);
	ww(AO_DL(0x00), 1);
	if (rr(PD_MISC(0x60))) {
		ww(PD_MISC(0x60), rr(PD_MISC(0x60)));
	}
	printf("MD: DPMAIF: started: PIT %u @%llx, BAT %u @%llx, FRG %u @%llx, DRB %u @%llx; bat ridx %u pit widx %u\n",
	    PIT_N, mpa(OFF_PIT), BAT_N, mpa(OFF_BAT), FRG_N, mpa(OFF_FRG), DRB_N, mpa(OFF_DRB), rr(DL_SRAM(0xd8)) & 0xffff,
	    rr(DL_SRAM(0x60)) & 0x3ffff);
}

static int
dpmaif_start(void)
{
	lck_mtx_lock(&dp_lock);
	if (dp.started) {
		lck_mtx_unlock(&dp_lock);
		return 0;
	}
	if (!dp.mem) {
		if (kmem_alloc_contig(kernel_map, &dp.mem, TABLE_BYTES, PAGE_MASK, 0, 0, KMA_DATA | KMA_ZERO | KMA_PERMANENT,
		    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			lck_mtx_unlock(&dp_lock);
			printf("MD: DPMAIF: no %u bytes of contiguous descriptor memory\n", TABLE_BYTES);
			return ENOMEM;
		}
		dp.mem_pa = ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)dp.mem));
	}
	if (!dp.pool && kmem_alloc(kernel_map, &dp.pool, POOL_BYTES, KMA_DATA | KMA_ZERO | KMA_PERMANENT,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		lck_mtx_unlock(&dp_lock);
		return ENOMEM;
	}
	if (!dp.pkt) {
		dp.pkt = kalloc_data(64 * 1024, Z_WAITOK);
		dp.ao = ml_io_map(DP_AO_PA, 0x1000);
		dp.pd = ml_io_map(DP_PD_PA, 0x3000);
	}
	/* BAT entries point at their buffers for good; buffers are re-armed by count only */
	for (uint32_t i = 0; i < BAT_N; i++) {
		uint64_t a = dp_buffer_pa(i * RX_STRIDE);
		*(uint32_t *)mva(OFF_BAT + i * 8) = (uint32_t)a;
		*(uint32_t *)mva(OFF_BAT + i * 8 + 4) = (uint32_t)(a >> 32) & 0xff;
		dp.bat_done[i] = 0;
	}
	for (uint32_t i = 0; i < FRG_N; i++) {
		uint64_t a = dp_buffer_pa(POOL_FRG + i * FRG_BUF);
		*(uint32_t *)mva(OFF_FRG + i * 8) = (uint32_t)a;
		*(uint32_t *)mva(OFF_FRG + i * 8 + 4) = (uint32_t)(a >> 32) & 0xff;
		dp.frg_done[i] = 0;
	}
	dp.bat_wr = BAT_N - 1;          /* the last entry is not handed over yet */
	dp.frg_wr = FRG_N - 1;
	dp.bat_done[BAT_N - 1] = 1;
	dp.frg_done[FRG_N - 1] = 1;
	dp.pit_rd = 0;
	bzero(dp.drb_wr, sizeof(dp.drb_wr));
	dp.pkt_len = 0;
	flush_dcache64((addr64_t)dp.pool, POOL_BYTES, FALSE);
	flush_dcache64((addr64_t)dp.mem_pa, TABLE_BYTES, TRUE);
	dp_hw_init();
	dp.started = true;
	lck_mtx_unlock(&dp_lock);
	return 0;
}

/* ---- pdp_ip0 ---- */

static void
dp_deliver(int chan, const uint8_t *p, uint32_t n)
{
	dp.rx_pkts++;
	dp.rx_bytes += n;
	dp.last_traffic = mach_absolute_time();
	if (dp.shown < 40 && n >= 20) {
		dp.shown++;
		if ((p[0] >> 4) == 4) {
			printf("MD: DPMAIF rx ccmni%d %u bytes: IPv4 proto %u %u.%u.%u.%u -> %u.%u.%u.%u\n", chan, n, p[9], p[12],
			    p[13], p[14], p[15], p[16], p[17], p[18], p[19]);
		} else {
			printf("MD: DPMAIF rx ccmni%d %u bytes: %02x %02x %02x %02x ...\n", chan, n, p[0], p[1], p[2], p[3]);
		}
	}
	if (pdp_transport >= 0 && chan != pdp_transport % 100) {
		dp.rx_chan_other++;     /* other PDNs (IMS ...) have no interface yet */
		return;
	}
	ifnet_t ifp = dp.ifp;
	if (!ifp || !(ifnet_flags(ifp) & IFF_UP) || n == 0) {
		dp.rx_drop++;
		return;
	}
	mbuf_t m;
	if (mbuf_allocpacket(MBUF_DONTWAIT, n, NULL, &m) != 0) {
		dp.rx_drop++;
		return;
	}
	if (mbuf_copyback(m, 0, n, p, MBUF_DONTWAIT) != 0) {
		mbuf_freem(m);
		dp.rx_drop++;
		return;
	}
	mbuf_pkthdr_setrcvif(m, ifp);
	mbuf_pkthdr_setheader(m, mbuf_data(m));
	uint32_t af = (p[0] >> 4) == 6 ? AF_INET6 : AF_INET;
	bpf_tap_in(ifp, DLT_NULL, m, &af, sizeof(af));
	struct ifnet_stat_increment_param st = { 0 };
	st.packets_in = 1;
	st.bytes_in = n;
	(void)ifnet_input(ifp, m, &st);
}

/* Factory LHIF queue IDs 2 and 3 select the normal and IMS hardware
 * queues. The modem requests this mapping for each new data connection. */
static bool
ccmni_map_queue(uint32_t channel, uint32_t modem_queue)
{
	if (channel >= sizeof(dp.tx_queue) || (modem_queue != 2 && modem_queue != 3)) {
		return false;
	}
	uint8_t queue = modem_queue == 2 ? 0 : 3;
	lck_mtx_lock(&dp_lock);
	dp.tx_queue[channel] = queue;
	lck_mtx_unlock(&dp_lock);
	printf("MD: ccmni%u mapped to DPMAIF TX queue %u\n", channel, queue);
	return true;
}

static uint32_t
dp_tx_read_index(uint32_t queue)
{
	return ((rr(UL_SRAM(0x70 + queue * 4)) >> 16) & 0xffff) / 2;
}

/* Send one raw IP packet on the active cellular interface. */
static int
dp_tx(const void *data, uint32_t n)
{
	if (!dp.started || n == 0 || n > TX_BUF) {
		return EINVAL;
	}
	int transport = pdp_transport;
	uint32_t channel = transport < 0 ? 0 : (uint32_t)transport % 100;
	if (channel >= sizeof(dp.tx_queue)) {
		return EINVAL;
	}
	uint32_t queue = dp.tx_queue[channel];
	uint32_t rd = dp_tx_read_index(queue);
	uint32_t free = (rd + DRB_N - dp.drb_wr[queue] - 1) % DRB_N;
	if (free < 2) {
		dp.tx_full++;
		return ENOBUFS;
	}
	uint32_t i = dp.drb_wr[queue], slot = queue * (DRB_N / 2) + i / 2;
	uint32_t drb = OFF_DRB + (queue * DRB_N + i) * 8;
	uint32_t offset = POOL_TX + slot * TX_BUF;
	uint64_t a = dp_buffer_pa(offset);
	memcpy((void *)(dp.pool + offset), data, n);
	clean_dcache64((addr64_t)a, n, TRUE);
	uint32_t *msg = (uint32_t *)mva(drb), *pd = (uint32_t *)mva(drb + 8);
	msg[0] = 1u | (1u << 2) | (n << 16);            /* dtyp MSG, c_bit, packet_len */
	msg[1] = channel << 16;
	pd[0] = 0u | ((uint32_t)((a >> 32) & 0xff) << 8) | (n << 16);    /* dtyp PD, last */
	pd[1] = (uint32_t)a;
	clean_dcache64((addr64_t)mpa(drb), 16, TRUE);
	__builtin_arm_dsb(0xf);
	dp.drb_wr[queue] = (i + 2) % DRB_N;
	if (!add_reg(PD_UL(0xb0 + queue * 4), 2 * 2)) {             /* 2 DRBs = 4 words */
		return EIO;
	}
	dp.tx_pkts++;
	dp.tx_bytes += n;
	dp.last_traffic = mach_absolute_time();
	return 0;
}

/* give consumed buffers back: entries from the write index while they are done and the MD has room */
static void
dp_refill(void)
{
	uint32_t rd = rr(DL_SRAM(0xd8)) & 0xffff, n = 0;
	while (dp.bat_done[dp.bat_wr] && (dp.bat_wr + 1) % BAT_N != rd) {
		dp.bat_done[dp.bat_wr] = 0;
		dp.bat_wr = (dp.bat_wr + 1) % BAT_N;
		n++;
	}
	if (n) {
		(void)add_reg(PD_DL(0x04), n);
	}
	rd = rr(DL_SRAM(0x78)) & 0xffff;
	n = 0;
	while (dp.frg_done[dp.frg_wr] && (dp.frg_wr + 1) % FRG_N != rd) {
		dp.frg_done[dp.frg_wr] = 0;
		dp.frg_wr = (dp.frg_wr + 1) % FRG_N;
		n++;
	}
	if (n) {
		(void)add_reg(PD_DL(0x04), 0x10000 | n);
	}
}

static void
ccmni_poll(void)
{
	if (!dp.started) {
		return;
	}
	lck_mtx_lock(&dp_lock);
	/* A polling owner must acknowledge the same latched events as the IRQ
	* handler. Snapshot first so an event raised during draining remains pending. */
	uint32_t ul = rr(PD_MISC(0x00)), dl = rr(PD_MISC(0x50)), busy = rr(PD_MISC(0x60));
	if (ul) {
		dp.serviced_ul |= ul;
		dp.ul_done += (ul & 1) != 0;
		dp.ul_notready += (ul & (1u << 10)) != 0;
		dp.ul_power_wait += (ul & (1u << 15)) != 0;
		ww(PD_MISC(0x00), ul);
	}
	if (dl) { dp.serviced_dl |= dl; ww(PD_MISC(0x50), dl); }
	if (busy) { dp.busy_acks++; ww(PD_MISC(0x60), busy); }
	uint32_t wr = rr(DL_SRAM(0x60)) & 0x3ffff, done = 0;
	while (dp.pit_rd != wr && wr < PIT_N && done < 256) {
		uint64_t pa = mpa(OFF_PIT + dp.pit_rd * 16);
		flush_dcache64((addr64_t)pa, 16, TRUE);
		__builtin_arm_dsb(0xf);
		const uint32_t *e = (const uint32_t *)mva(OFF_PIT + dp.pit_rd * 16);
		uint32_t w0 = e[0];
		if (w0 & 1) {                                   /* msg: a new packet, its CCMNI channel */
			dp.chan = (int)((w0 >> 16) & 0xff);
			dp.drop = (w0 >> 31) & 1;
			dp.pkt_len = 0;
		} else {
			bool frag = (w0 >> 2) & 1, more = (w0 >> 1) & 1;
			uint32_t bid = ((w0 >> 3) & 0x1fff) | (((e[3] >> 8) & 7) << 13), len = w0 >> 16;
			uint64_t data = ((uint64_t)e[2] << 32) | e[1];
			uint32_t limit = frag ? FRG_N : BAT_N, bsz = frag ? FRG_BUF : PKT_BUF;
			uint32_t offset = frag ? POOL_FRG + bid * FRG_BUF : bid * RX_STRIDE;
			uint64_t base = bid < limit ? dp_buffer_pa(offset) : 0;
			if (bid >= limit || data < base || len > bsz || data - base > bsz - len ||
			    dp.pkt_len + len > 64 * 1024) {
				dp.drop = true;
				dp.rx_drop++;
			} else {
				vm_offset_t addr = dp.pool + offset + (data - base);
				flush_dcache64(addr, len, FALSE);
				memcpy(dp.pkt + dp.pkt_len, (const void *)addr, len);
				dp.pkt_len += len;
			}
			if (bid < limit) {
				(frag ? dp.frg_done : dp.bat_done)[bid] = 1;
			}
			if ((e[3] >> 16) & 1) {
				dp.drop = true;         /* "ig": the MD asks us to ignore this packet */
			}
			if (!more) {
				if (!dp.drop) {
					dp_deliver(dp.chan, dp.pkt, dp.pkt_len);
				} else {
					dp.rx_drop++;
				}
				dp.pkt_len = 0;
			}
		}
		dp.pit_rd = (dp.pit_rd + 1) % PIT_N;
		done++;
	}
	if (done) {
		(void)add_reg(PD_DL(0x24), done);               /* release the PIT entries */
		dp_refill();
	}
	lck_mtx_unlock(&dp_lock);
}

static bool
ccmni_busy(void)
{
	uint64_t ns;
	if (!dp.started) {
		return false;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - dp.last_traffic, &ns);
	return ns < 500 * NSEC_PER_MSEC;
}

static errno_t
pdp_output(ifnet_t ifp, mbuf_t m)
{
	static uint8_t buf[TX_BUF];
	while (m) {
		mbuf_t next = mbuf_nextpkt(m);
		mbuf_setnextpkt(m, NULL);
		size_t n = mbuf_pkthdr_len(m);
		int e = EMSGSIZE;
		if (n <= TX_BUF) {
			lck_mtx_lock(&dp_lock);
			if (mbuf_copydata(m, 0, n, buf) == 0) {
				uint32_t af = (buf[0] >> 4) == 6 ? AF_INET6 : AF_INET;
				bpf_tap_out(ifp, DLT_NULL, m, &af, sizeof(af));
				e = dp_tx(buf, (uint32_t)n);
			}
			lck_mtx_unlock(&dp_lock);
		}
		ifnet_stat_increment_out(ifp, e ? 0 : 1, e ? 0 : (uint32_t)n, e ? 1 : 0);
		mbuf_freem(m);
		m = next;
	}
	return 0;
}

static errno_t
pdp_demux(__unused ifnet_t ifp, mbuf_t m, __unused char *hdr, protocol_family_t *pf)
{
	while (m && mbuf_len(m) < 1) {
		m = mbuf_next(m);
	}
	if (!m) {
		return ENOENT;
	}
	uint8_t v = *(uint8_t *)mbuf_data(m) >> 4;
	*pf = v == 4 ? PF_INET : v == 6 ? PF_INET6 : PF_UNSPEC;
	return *pf == PF_UNSPEC ? ENOENT : 0;
}

static errno_t
pdp_add_proto(__unused ifnet_t ifp, protocol_family_t pf, __unused const struct ifnet_demux_desc *d, __unused uint32_t n)
{
	return pf == PF_INET || pf == PF_INET6 ? 0 : ENOPROTOOPT;
}

static errno_t
pdp_del_proto(__unused ifnet_t ifp, __unused protocol_family_t pf)
{
	return 0;
}

static bool
pdp_matches_ipv4(const struct sockaddr *sa, uint32_t address)
{
	struct sockaddr_in sin;

	if (!sa || sa->sa_family != AF_INET || sa->sa_len < sizeof(sin)) {
		return false;
	}
	memcpy(&sin, sa, sizeof(sin));
	return sin.sin_addr.s_addr == address;
}

static errno_t
pdp_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
	switch (cmd) {
	case SIOCSIFADDR:
	case SIOCAIFADDR: {
		ifaddr_t ifa = data;
		if (__atomic_load_n(&pdp_address_io.thread, __ATOMIC_ACQUIRE) == current_thread() &&
		    !pdp_address_io.ifaddr) {
			IFA_LOCK(ifa);
			if (pdp_matches_ipv4(ifa->ifa_addr, pdp_address_io.address)) {
				IFA_ADDREF_LOCKED(ifa);
				pdp_address_io.ifaddr = ifa;
				/* XNU marks only a newly allocated address this way until in_ifinit finishes. */
				pdp_address_io.created = (ifa->ifa_debug & IFD_NOTREADY) != 0;
			}
			IFA_UNLOCK(ifa);
		}
		return 0;
	}
	case SIOCDIFADDR:
		if (__atomic_load_n(&pdp_address_io.thread, __ATOMIC_ACQUIRE) == current_thread() &&
		    pdp_address_io.ifaddr != data) {
			return EADDRNOTAVAIL;
		}
		return 0;
	case SIOCSIFDSTADDR:
		/* The bearer setup raises the link once its address and route are ready. */
		return 0;
	case SIOCSIFFLAGS:
		ifnet_set_flags(ifp, (ifnet_flags(ifp) & IFF_UP) ? IFF_RUNNING : 0, IFF_RUNNING);
		return 0;
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		return 0;
	default:
		return EOPNOTSUPP;
	}
}

static errno_t
pdp_proto_input(__unused ifnet_t ifp, protocol_family_t pf, mbuf_t m, __unused char *hdr)
{
	if (proto_input(pf, m) != 0) {
		mbuf_freem(m);
	}
	return 0;
}

static errno_t
pdp_pre_output(__unused ifnet_t ifp, protocol_family_t pf, __unused mbuf_t *m, __unused const struct sockaddr *dest,
    __unused void *route, char *frame_type, __unused char *ll_dest)
{
	*(protocol_family_t *)(void *)frame_type = pf;
	return 0;
}

static void
pdp_detach(__unused ifnet_t ifp)
{
}

static errno_t
pdp_attach_ip(ifnet_t ifp, protocol_family_t pf)
{
	struct ifnet_attach_proto_param pp = { 0 };
	pp.input = pdp_proto_input;
	pp.pre_output = pdp_pre_output;
	return ifnet_attach_protocol(ifp, pf, &pp);
}

static int
pdp_publish_interface(ifnet_t ifp)
{
	/* ifnet_attach announces the interface before it returns. A listener
	 * can immediately request IPv4 or IPv6 through the family plumber. */
	int e = proto_register_plumber(PF_INET6, IFNET_FAMILY_CELLULAR, pdp_attach_ip, NULL);
	if (e && e != EEXIST) {
		return e;
	}
	e = proto_register_plumber(PF_INET, IFNET_FAMILY_CELLULAR, pdp_attach_ip, NULL);
	if (e && e != EEXIST) {
		return e;
	}
	return ifnet_attach(ifp, NULL);
}

static int
pdp_attach(void)
{
	if (dp.ifp) {
		return 0;
	}
	struct ifnet_init_eparams init;
	bzero(&init, sizeof(init));
	init.ver = IFNET_INIT_CURRENT_VERSION;
	init.len = sizeof(init);
	init.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
	init.uniqueid = "mapple-ccmni0";
	init.uniqueid_len = sizeof("mapple-ccmni0") - 1;
	init.name = "pdp_ip";
	init.unit = 0;
	init.family = IFNET_FAMILY_CELLULAR;
	init.type = IFT_CELLULAR;
	init.output = pdp_output;
	init.demux = pdp_demux;
	init.add_proto = pdp_add_proto;
	init.del_proto = pdp_del_proto;
	init.ioctl = pdp_ioctl;
	init.detach = pdp_detach;
	ifnet_t ifp;
	int e = ifnet_allocate_extended(&init, &ifp);
	if (e) {
		return e;
	}
	ifnet_set_mtu(ifp, DP_MTU);
	ifnet_set_flags(ifp, IFF_POINTOPOINT | IFF_MULTICAST | IFF_NOARP, 0xffff);
	if ((e = pdp_publish_interface(ifp)) != 0) {
		ifnet_release(ifp);
		return e;
	}
	bpfattach(ifp, DLT_NULL, 4);
	dp.ifp = ifp;
	printf("MD: pdp_ip0 attached\n");
	return 0;
}

static bool
parse_ip(const char *s, uint32_t *out)
{
	uint32_t v = 0, part = 0, dots = 0;
	bool digit = false;
	for (; *s && *s != ' '; s++) {
		if (*s >= '0' && *s <= '9') {
			part = part * 10 + (uint32_t)(*s - '0');
			digit = true;
			if (part > 255) {
				return false;
			}
		} else if (*s == '.' && digit && dots < 3) {
			v = v << 8 | part;
			part = 0;
			digit = false;
			dots++;
		} else {
			return false;
		}
	}
	if (dots != 3 || !digit) {
		return false;
	}
	*out = htonl(v << 8 | part);
	return true;
}

static void
sin_set(struct sockaddr_in *s, uint32_t a)
{
	bzero(s, sizeof(*s));
	s->sin_len = sizeof(*s);
	s->sin_family = AF_INET;
	s->sin_addr.s_addr = a;
}

/* Keep the reference returned by RTM_ADD. A replacement has a different
 * rtentry even when it uses exactly the same address. rnh_lock keeps the
 * identity check and the deletion atomic with respect to route changes. */
static int
pdp_default_route(uint8_t command, uint32_t address, ifaddr_t ifaddr, struct rtentry **record, bool *changed)
{
	struct sockaddr_in dst, gateway, mask;
	struct rtentry *rt, *current = NULL;
	struct rt_addrinfo info = { 0 };
	int e = 0, flags = RTF_UP | RTF_STATIC;
	bool ours;

	*changed = false;
	sin_set(&dst, 0);
	sin_set(&gateway, address);
	sin_set(&mask, 0);
	lck_mtx_lock(rnh_lock);
	if (!rt_tables[AF_INET]) {
		e = EAFNOSUPPORT;
		goto unlock;
	}
	current = rt_lookup_coarse(TRUE, (struct sockaddr *)&dst, (struct sockaddr *)&mask, rt_tables[AF_INET]);
	if (command == RTM_ADD) {
		if (current) {
			goto unlock;
		}
		e = rtrequest_locked(RTM_ADD, (struct sockaddr *)&dst, (struct sockaddr *)&gateway,
		    (struct sockaddr *)&mask, flags, record);
		if (e == EEXIST) {
			e = 0; /* The existing default belongs to its installer. */
		} else if (!e) {
			rt = *record;
			RT_LOCK(rt);
			ours = rt->rt_ifp == dp.ifp && rt->rt_ifa == ifaddr;
			RT_UNLOCK(rt);
			if (ours) {
				*changed = true;
			} else {
				/* Our just-added route resolved through another interface. */
				(void)rtrequest_locked(RTM_DELETE, (struct sockaddr *)&dst, NULL,
				    (struct sockaddr *)&mask, flags, NULL);
				rtfree_locked(rt);
				*record = NULL;
				e = EADDRNOTAVAIL;
			}
		}
	} else if ((rt = *record) != NULL) {
		RT_LOCK(rt);
		ours = rt == current && (rt->rt_flags & (RTF_UP | RTF_CONDEMNED)) == RTF_UP &&
		    rt->rt_ifp == dp.ifp && rt->rt_ifa == ifaddr && pdp_matches_ipv4(rt->rt_gateway, address);
		RT_UNLOCK(rt);
		if (ours) {
			e = rtrequest_locked(RTM_DELETE, (struct sockaddr *)&dst, NULL,
			    (struct sockaddr *)&mask, flags, NULL);
			*changed = !e;
		}
		if (!e) {
			rtfree_locked(rt);
			*record = NULL;
		}
	}
unlock:
	if (current) {
		rtfree_locked(current);
	}
	lck_mtx_unlock(rnh_lock);
	if (*changed) {
		info.rti_info[RTAX_DST] = (struct sockaddr *)&dst;
		info.rti_info[RTAX_GATEWAY] = (struct sockaddr *)&gateway;
		info.rti_info[RTAX_NETMASK] = (struct sockaddr *)&mask;
		rt_missmsg(command, &info, flags, 0);
	}
	return e;
}

/* The address ioctl callback checks the selected ifaddr again after XNU
 * resolves the request, so a same-address replacement is never removed. */
static int
pdp_remove_address(socket_t so, uint32_t address, ifaddr_t expected)
{
	struct ifreq ifr = { 0 };
	struct sockaddr_in sin;
	ifaddr_t current;
	int e;

	strlcpy(ifr.ifr_name, "pdp_ip0", sizeof(ifr.ifr_name));
	sin_set(&sin, address);
	memcpy(&ifr.ifr_addr, &sin, sizeof(sin));
	current = ifa_ifwithaddr_scoped(&ifr.ifr_addr, ifnet_index(dp.ifp));
	if (!current) {
		return 0;
	}
	if (current != expected) {
		ifaddr_release(current);
		return 0;
	}
	ifaddr_release(current); /* expected still holds its own reference */
	pdp_address_io.ifaddr = expected;
	__atomic_store_n(&pdp_address_io.thread, current_thread(), __ATOMIC_RELEASE);
	e = sock_ioctl(so, SIOCDIFADDR, &ifr);
	__atomic_store_n(&pdp_address_io.thread, NULL, __ATOMIC_RELEASE);
	pdp_address_io.ifaddr = NULL;
	return e == EADDRNOTAVAIL ? 0 : e;
}

static int
pdp_configure(uint32_t address, bool route, uint64_t *generation)
{
	int e, undo;
	socket_t so;
	struct in_aliasreq ifra = { 0 };
	struct rtentry *new_route = NULL;
	ifaddr_t ifaddr;
	bool created, changed, removed_old_route = false;
	uint16_t previous_flags;

	if (generation) {
		*generation = 0;
	}
	if (md_mode < 2) {
		return ENXIO;
	}
	e = dpmaif_start();
	if (e) {
		return e;
	}
	lck_mtx_lock(&pdp_config_lock);
	e = pdp_attach();
	if (e) {
		goto out;
	}
	e = sock_socket(PF_INET, SOCK_DGRAM, 0, NULL, NULL, &so);
	if (e) {
		goto out;
	}
	strlcpy(ifra.ifra_name, "pdp_ip0", sizeof(ifra.ifra_name));
	sin_set(&ifra.ifra_addr, address);
	sin_set(&ifra.ifra_broadaddr, address);
	sin_set(&ifra.ifra_mask, 0xffffffff);
	pdp_address_io.address = address;
	pdp_address_io.ifaddr = NULL;
	pdp_address_io.created = false;
	__atomic_store_n(&pdp_address_io.thread, current_thread(), __ATOMIC_RELEASE);
	e = sock_ioctl(so, SIOCAIFADDR, &ifra);
	__atomic_store_n(&pdp_address_io.thread, NULL, __ATOMIC_RELEASE);
	ifaddr = pdp_address_io.ifaddr;
	pdp_address_io.ifaddr = NULL;
	created = pdp_address_io.created;
	if (!e && !ifaddr) {
		e = EADDRNOTAVAIL;
	}
	if (e) {
		goto rollback;
	}
	if (pdp_config.route && ifaddr != pdp_config.ifaddr) {
		e = pdp_default_route(RTM_DELETE, dp.addr, pdp_config.ifaddr, &pdp_config.route, &removed_old_route);
		if (e) {
			goto rollback;
		}
	}
	if (route) {
		e = pdp_default_route(RTM_ADD, address, ifaddr, &new_route, &changed);
		if (e) {
			goto rollback;
		}
	}
	previous_flags = ifnet_flags(dp.ifp);
	e = ifnet_set_flags(dp.ifp, IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);
	if (e) {
		goto rollback;
	}
	if (pdp_config.owns_address && ifaddr != pdp_config.ifaddr) {
		e = pdp_remove_address(so, dp.addr, pdp_config.ifaddr);
		if (e) {
			(void)ifnet_set_flags(dp.ifp, previous_flags, IFF_UP | IFF_RUNNING);
			goto rollback;
		}
	}
	pdp_config.owns_address = created || (ifaddr == pdp_config.ifaddr && pdp_config.owns_address);
	if (pdp_config.ifaddr) {
		ifaddr_release(pdp_config.ifaddr);
	}
	pdp_config.ifaddr = ifaddr;
	if (new_route) {
		if (pdp_config.route) {
			rtfree(pdp_config.route); /* a previously deleted or replaced route */
		}
		pdp_config.route = new_route;
	}
	dp.addr = address;
	if (++pdp_config.generation == 0) {
		++pdp_config.generation;
	}
	if (generation) {
		*generation = pdp_config.generation;
	}
	goto close;
rollback:
	if (new_route) {
		(void)pdp_default_route(RTM_DELETE, address, ifaddr, &new_route, &changed);
		if (new_route) {
			rtfree(new_route);
		}
	}
	if (removed_old_route) {
		undo = pdp_default_route(RTM_ADD, dp.addr, pdp_config.ifaddr, &pdp_config.route, &changed);
		if (undo) {
			printf("MD: restoring previous pdp_ip0 route failed (%d)\n", undo);
		}
	}
	if (created) {
		(void)pdp_remove_address(so, address, ifaddr);
	}
	if (ifaddr) {
		ifaddr_release(ifaddr);
	}
close:
	sock_close(so);
out:
	lck_mtx_unlock(&pdp_config_lock);
	return e;
}

/* XNU may leave an automatic IPv6 link-local address on an idle interface. */
static int
pdp_down_if_idle(void)
{
	ifaddr_t *addresses = NULL;
	bool in_use = false;
	int e = ifnet_get_address_list(dp.ifp, &addresses);

	if (e == ENXIO) {
		return ifnet_set_flags(dp.ifp, 0, IFF_UP | IFF_RUNNING);
	}
	if (e) {
		return e;
	}
	for (unsigned i = 0; addresses && addresses[i] && !in_use; i++) {
		sa_family_t family = ifaddr_address_family(addresses[i]);
		if (family == AF_INET) {
			in_use = true;
		} else if (family == AF_INET6) {
			struct sockaddr_in6 addr;
			e = ifaddr_address(addresses[i], (struct sockaddr *)&addr, sizeof(addr));
			if (e) {
				break;
			}
			in_use = !IN6_IS_ADDR_LINKLOCAL(&addr.sin6_addr);
		}
	}
	if (addresses) {
		ifnet_free_address_list(addresses);
	}
	if (e) {
		return e;
	}
	return in_use ? 0 : ifnet_set_flags(dp.ifp, 0, IFF_UP | IFF_RUNNING);
}

/* Recheck the radio after waiting for earlier BSD configuration. A later
 * BSD setup always runs after this one, even when it reuses the address. */
static int
pdp_unconfigure_expected(uint32_t address, uint64_t generation, uint64_t expected_ifups)
{
	socket_t so;
	bool changed, replaced;
	int e = 0;

	lck_mtx_lock(&pdp_config_lock);
	lck_mtx_lock(&md_event_lock);
	replaced = wds_link.ifups != expected_ifups;
	lck_mtx_unlock(&md_event_lock);
	if (replaced || !generation || generation != pdp_config.generation ||
	    dp.addr != address || !pdp_config.ifaddr) {
		goto out;
	}
	if (pdp_config.owns_address) {
		e = sock_socket(PF_INET, SOCK_DGRAM, 0, NULL, NULL, &so);
		if (e) {
			goto out;
		}
		e = pdp_remove_address(so, address, pdp_config.ifaddr);
		sock_close(so);
		if (e) {
			goto out;
		}
	}
	e = pdp_default_route(RTM_DELETE, address, pdp_config.ifaddr, &pdp_config.route, &changed);
	if (e) {
		goto out;
	}
	/* Preserve any address installed independently on pdp_ip0, including a
	 * replacement installed by iOS with this same numeric IPv4 address. */
	e = pdp_down_if_idle();
	if (!e) {
		ifaddr_release(pdp_config.ifaddr);
		pdp_config.ifaddr = NULL;
		pdp_config.owns_address = false;
		dp.addr = 0;
	}
out:
	lck_mtx_unlock(&pdp_config_lock);
	return e;
}

static uint16_t
ip_sum(const uint8_t *p, uint32_t n)
{
	uint32_t s = 0;
	for (uint32_t i = 0; i + 1 < n; i += 2) {
		s += (uint32_t)p[i] << 8 | p[i + 1];
	}
	if (n & 1) {
		s += (uint32_t)p[n - 1] << 8;
	}
	while (s >> 16) {
		s = (s & 0xffff) + (s >> 16);
	}
	return (uint16_t)~s;
}

/* ICMP echo from our address straight into DPMAIF: replies show up as "MD: DPMAIF rx" lines */
static int
dp_ping(uint32_t dst, int count)
{
	uint8_t p[84];
	int e = 0;
	for (int k = 0; k < count && !e; k++) {
		bzero(p, sizeof(p));
		p[0] = 0x45;
		p[2] = 0;
		p[3] = sizeof(p);
		p[4] = 0x4d;
		p[5] = (uint8_t)k;
		p[8] = 64;
		p[9] = 1;                       /* ICMP */
		memcpy(p + 12, &dp.addr, 4);
		memcpy(p + 16, &dst, 4);
		uint16_t c = ip_sum(p, 20);
		p[10] = (uint8_t)(c >> 8);
		p[11] = (uint8_t)c;
		p[20] = 8;                      /* echo request */
		p[24] = 0x6d;
		p[25] = 0x70;
		p[27] = (uint8_t)k;
		memcpy(p + 28, "mapple ccmni ping", 17);
		c = ip_sum(p + 20, sizeof(p) - 20);
		p[22] = (uint8_t)(c >> 8);
		p[23] = (uint8_t)c;
		lck_mtx_lock(&dp_lock);
		e = dp_tx(p, sizeof(p));
		lck_mtx_unlock(&dp_lock);
		delay_for_interval(200, NSEC_PER_MSEC);
	}
	return e;
}

static void
dp_status(void)
{
	if (!dp.started) {
		OUT("dpmaif: not started (md boot cycle data, or md data start)\n");
		return;
	}
	OUT("dpmaif: pit rd %u hw wr %u, bat wr %u hw rd %u, frg wr %u hw rd %u, drb wr %u hw rd %u\n", dp.pit_rd,
	    rr(DL_SRAM(0x60)) & 0x3ffff, dp.bat_wr, rr(DL_SRAM(0xd8)) & 0xffff, dp.frg_wr, rr(DL_SRAM(0x78)) & 0xffff,
	    dp.drb_wr[0], dp_tx_read_index(0));
	if (dp.drb_wr[3]) { OUT("IMS queue drb wr %u hw rd %u\n", dp.drb_wr[3], dp_tx_read_index(3)); }
	OUT("rx %llu pkts %llu bytes (%llu dropped, %llu on other channels), tx %llu pkts %llu bytes (%llu ring full)\n",
	    dp.rx_pkts, dp.rx_bytes, dp.rx_drop, dp.rx_chan_other, dp.tx_pkts, dp.tx_bytes, dp.tx_full);
	OUT("isr ul %08x dl %08x, ip busy %08x, dl dbg %08x, ul dbg %08x\n", rr(PD_MISC(0x00)), rr(PD_MISC(0x50)),
	    rr(PD_MISC(0x60)), rr(PD_DL(0xb4)), rr(PD_UL(0x88)));
	OUT("serviced ul %08x dl %08x, ip busy acknowledgments %llu\n", dp.serviced_ul, dp.serviced_dl, dp.busy_acks);
	OUT("uplink queue 0 events: completed %llu, modem not ready %llu, power wait %llu\n",
	    dp.ul_done, dp.ul_notready, dp.ul_power_wait);
	OUT("pdp_ip0: %s\n", dp.ifp ? ((ifnet_flags(dp.ifp) & IFF_UP) ? "up" : "down") : "not attached");
}

/* "md data start | status | up ADDR [route] | down | ping ADDR [N]" */
static void
ccmni_link(const char *args)
{
	while (*args == ' ') {
		args++;
	}
	if (md_mode < 2) {
		OUT("md data: needs mp_md=2\n");
		return;
	}
	if (strncmp(args, "start", 5) == 0) {
		OUT("dpmaif start: %d\n", dpmaif_start());
		dp_status();
	} else if (strncmp(args, "up ", 3) == 0) {
		uint32_t a;
		if (!parse_ip(args + 3, &a)) {
			OUT("md data up A.B.C.D [route]: the bearer's address (AT+CGPADDR)\n");
			return;
		}
		int e = pdp_configure(a, strnstr(args, "route", 128) != NULL, NULL);
		OUT("pdp_ip0 up %s: %d\n", args + 3, e);
	} else if (strncmp(args, "down", 4) == 0) {
		lck_mtx_lock(&pdp_config_lock);
		if (dp.ifp) {
			ifnet_set_flags(dp.ifp, 0, IFF_UP | IFF_RUNNING);
		}
		lck_mtx_unlock(&pdp_config_lock);
		OUT("pdp_ip0 down\n");
	} else if (strncmp(args, "ping ", 5) == 0) {
		uint32_t a;
		int n = 3;
		const char *c = strchr(args + 5, ' ');
		if (c) {
			n = MAX(1, MIN(20, (int)strtol(c + 1, NULL, 10)));
		}
		if (!parse_ip(args + 5, &a) || !dp.started || !dp.addr) {
			OUT("md data ping A.B.C.D [N]: after md data up\n");
			return;
		}
		OUT("ping: %d (replies: MD: DPMAIF rx lines)\n", dp_ping(a, n));
	} else {
		dp_status();
	}
}

/* ============================================================================================== MIPC */
/*
 * MIPC: MediaTek's binary modem control protocol (mtkfusionrild's ttyCMIPC0..9 = CCCI channels 215/214, 217/216 ...,
 * ring queue 5), the fallback when no AT command binds the bearer to CCMNI0. Frame: 16-byte header {u32 magic
 * 0x24541984, u32 0, u8 ps (SIM slot 1/2, 0xff = global), u8 0, u16 msg id, u16 transaction id, u16 payload length},
 * then TLVs {u16 id, u16 len, value} each padded to 8 bytes. Result TLV 0x0000 (u32) in every CNF.
 * Message ids: libmipc.so's mipcIdToString switch (run for every id on the host, scratchpad mipc/idmap.py); TLV ids:
 * what libmtkmipc-ril.so's handlers write and read (mipc/fnscan.py); DATA_ACT layout and CNF TLVs:
 * MT6895-Mainline/modemmanager-mtk-soc mm-mtk-mipc.c (GPL, reference only).
 */
/* MIPC_CODEC_BEGIN (pure C, host-tested: scratchpad mipc/tmipc.c extracts this block) */
#define MIPC_MAGIC              0x24541984u
#define MIPC_HDR                16
#define MIPC_TEST_REQ           0x0305
#define MIPC_OPEN_REQ           0x0301
#define MIPC_REGISTER_IND_REQ   0x0307
#define MIPC_DATA_ACT_REQ       0x0201
#define MIPC_DATA_DEACT_REQ     0x0203
#define MIPC_DATA_GET_CALL_REQ  0x0205
#define MIPC_NW_GET_RADIO_REQ   0x0401
#define MIPC_NW_SET_RADIO_REQ   0x0403
#define MIPC_NW_GET_REG_REQ     0x0407
#define MIPC_NW_GET_PS_REQ      0x040d
#define MIPC_NW_GET_SIGNAL_REQ  0x0411
#define MIPC_NW_GET_CS_REQ      0x042f
#define MIPC_SIM_STATUS_REQ     0x050f
#define MIPC_SIM_IMSI_REQ       0x0513
#define MIPC_CNF(req)           ((uint16_t)((req) + 1))

/* DATA_ACT_CALL_CNF (0x202) */
#define MIPC_T_RESULT           0x0000
#define MIPC_T_CALL_ID          0x0100
#define MIPC_T_MTU              0x0123
#define MIPC_T_INTERFACE_ID     0x0125
#define MIPC_T_IPV4_PREFIX      0x0128
#define MIPC_T_TRANS_INTF_ID    0x012a
#define MIPC_T_IPV4             0x8104
#define MIPC_T_DNS1             0x810e
#define MIPC_T_DNS2             0x810f
#define MIPC_T_IPV4_GW          0x8121

struct mipc_buf {
	uint8_t *p;
	uint32_t len, cap;
	bool overflow;
};

static void
mipc_put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void
mipc_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint16_t
mipc_get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t
mipc_get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* a frame: header now, TLVs appended, length fixed by mipc_end */
static void
mipc_begin(struct mipc_buf *b, uint16_t msg, uint8_t ps, uint16_t txid)
{
	b->len = 0;
	b->overflow = b->cap < MIPC_HDR;
	if (b->overflow) {
		return;
	}
	memset(b->p, 0, MIPC_HDR);
	mipc_put32(b->p, MIPC_MAGIC);
	b->p[8] = ps;
	mipc_put16(b->p + 10, msg);
	mipc_put16(b->p + 12, txid);
	b->len = MIPC_HDR;
}

static void
mipc_tlv(struct mipc_buf *b, uint16_t id, const void *v, uint16_t n)
{
	uint32_t blk = (4u + n + 7) & ~7u;
	if (b->overflow || b->len + blk > b->cap || b->len + blk - MIPC_HDR > 0xffff) {
		b->overflow = true;
		return;
	}
	uint8_t *p = b->p + b->len;
	memset(p, 0, blk);
	mipc_put16(p, id);
	mipc_put16(p + 2, n);
	if (n) {
		memcpy(p + 4, v, n);
	}
	b->len += blk;
}

static void
mipc_tlv_u8(struct mipc_buf *b, uint16_t id, uint8_t v)
{
	mipc_tlv(b, id, &v, 1);
}

static void
mipc_tlv_u32(struct mipc_buf *b, uint16_t id, uint32_t v)
{
	uint8_t t[4];
	mipc_put32(t, v);
	mipc_tlv(b, id, t, 4);
}

/* a C string with its NUL */
static void
mipc_tlv_str(struct mipc_buf *b, uint16_t id, const char *s)
{
	mipc_tlv(b, id, s, (uint16_t)(strlen(s) + 1));
}

/* total length, or 0 when it did not fit */
static uint32_t
mipc_end(struct mipc_buf *b)
{
	if (b->overflow) {
		return 0;
	}
	mipc_put16(b->p + 14, (uint16_t)(b->len - MIPC_HDR));
	return b->len;
}

/* INTERNAL_OPEN_REQ: version 2, client name, USIR 1 */
static uint32_t
mipc_open_req(struct mipc_buf *b, uint16_t txid, const char *name)
{
	mipc_begin(b, MIPC_OPEN_REQ, 0xff, txid);
	mipc_tlv_u32(b, 0x0100, 2);
	mipc_tlv_str(b, 0x0101, name);
	mipc_tlv_u8(b, 0x0102, 1);
	return mipc_end(b);
}

/* a request with only the first byte TLV 0x0100 (SIM_STATUS: 1, as the RIL) or nothing */
static uint32_t
mipc_simple_req(struct mipc_buf *b, uint16_t msg, uint8_t ps, uint16_t txid, int u8_100)
{
	mipc_begin(b, msg, ps, txid);
	if (u8_100 >= 0) {
		mipc_tlv_u8(b, 0x0100, (uint8_t)u8_100);
	}
	return mipc_end(b);
}

/* DATA_ACT_CALL_REQ (0x201) for one APN, in the stock TLV order; pdp 1 IP, 2 IPV6, 3 IPV4V6 (RmmDcUtility) */
static uint32_t
mipc_data_act_req(struct mipc_buf *b, uint8_t ps, uint16_t txid, const char *apn, const char *user, const char *pass,
    uint8_t pdp)
{
	static uint8_t desc[672];       /* URSP traffic descriptor: DNN at +4 (length at +1), next header 0xff at +414 */
	size_t al = strlen(apn);
	if (al > 99 || strlen(user) > 63 || strlen(pass) > 63) {
		return 0;
	}
	mipc_begin(b, MIPC_DATA_ACT_REQ, ps, txid);
	mipc_tlv_str(b, 0x8106, user);
	mipc_tlv_u32(b, 0x010f, 0);                     /* URSP evaluation */
	mipc_tlv_str(b, 0x8107, pass);
	mipc_tlv_u8(b, 0x0108, 127);                    /* IPv4v6 fallback */
	mipc_tlv_str(b, 0x0101, apn);
	mipc_tlv_u32(b, 0x0109, 0x7FFDFFFFu);           /* bearer bitmask */
	mipc_tlv_u32(b, 0x0102, 1);                     /* APN type default */
	mipc_tlv_u8(b, 0x010a, 0);                      /* reuse flag */
	mipc_tlv_u8(b, 0x0103, pdp);
	mipc_tlv_u32(b, 0x010c, 0);                     /* APN index */
	mipc_tlv_u8(b, 0x0104, pdp);                    /* roaming PDP type */
	memset(desc, 0, sizeof(desc));
	desc[1] = (uint8_t)al;
	memcpy(desc + 4, apn, al);
	desc[414] = 0xff;
	mipc_tlv(b, 0x010d, desc, sizeof(desc));
	mipc_tlv_u8(b, 0x0105, user[0] || pass[0] ? 3 : 0);    /* auth: none, or PAP/CHAP */
	return mipc_end(b);
}

static uint32_t
mipc_data_deact_req(struct mipc_buf *b, uint8_t ps, uint16_t txid, uint8_t call_id)
{
	mipc_begin(b, MIPC_DATA_DEACT_REQ, ps, txid);
	mipc_tlv_u8(b, 0x0101, call_id);
	mipc_tlv_u8(b, 0x0102, 1);                      /* normal */
	return mipc_end(b);
}

struct mipc_frame {
	uint16_t msg, txid, plen;
	uint8_t ps;
	const uint8_t *payload;
};

/*
 * One frame from the front of a byte stream: >0 consumed bytes and *f filled, 0 need more, <0 bytes of noise to
 * drop (no magic at the front).
 */
static int32_t
mipc_pop(const uint8_t *s, uint32_t n, struct mipc_frame *f)
{
	uint32_t i = 0;
	while (i + 4 <= n && mipc_get32(s + i) != MIPC_MAGIC) {
		i++;
	}
	if (i + 4 > n) {
		return n > 3 ? -(int32_t)(n - 3) : 0;  /* no magic: keep a possibly split one */
	}
	if (i) {
		return -(int32_t)i;
	}
	if (n < MIPC_HDR) {
		return 0;
	}
	if (mipc_get32(s + 4) != 0 || s[9] != 0) {
		return -1;
	}
	uint32_t pl = mipc_get16(s + 14);
	if (n < MIPC_HDR + pl) {
		return 0;
	}
	f->ps = s[8];
	f->msg = mipc_get16(s + 10);
	f->txid = mipc_get16(s + 12);
	f->plen = (uint16_t)pl;
	f->payload = s + MIPC_HDR;
	return (int32_t)(MIPC_HDR + pl);
}

/* the first TLV id in a payload: true and its value */
static bool
mipc_find(const uint8_t *p, uint32_t n, uint16_t id, const uint8_t **v, uint16_t *vl)
{
	for (uint32_t o = 0; o + 4 <= n;) {
		uint16_t t = mipc_get16(p + o), l = mipc_get16(p + o + 2);
		uint32_t blk = (4u + l + 7) & ~7u;
		if (o + 4 + l > n) {
			return false;
		}
		if (t == id) {
			*v = p + o + 4;
			*vl = l;
			return true;
		}
		o += blk;
	}
	return false;
}

static bool
mipc_u32(const uint8_t *p, uint32_t n, uint16_t id, uint32_t *out)
{
	const uint8_t *v;
	uint16_t l;
	if (!mipc_find(p, n, id, &v, &l) || l < 1) {
		return false;
	}
	*out = l >= 4 ? mipc_get32(v) : l >= 2 ? mipc_get16(v) : v[0];
	return true;
}

struct mipc_act {
	uint32_t result, interface_id, trans_intf_id, prefix, mtu;
	uint8_t call_id;
	uint8_t ipv4[4], gw[4], dns[2][4];
	bool have_ip;
};

/* DATA_ACT_CALL_CNF; false only if malformed (no result) */
static bool
mipc_parse_act(const uint8_t *p, uint32_t n, struct mipc_act *a)
{
	const uint8_t *v;
	uint16_t l;
	uint32_t x;
	memset(a, 0, sizeof(*a));
	if (!mipc_u32(p, n, MIPC_T_RESULT, &a->result)) {
		return false;
	}
	if (mipc_u32(p, n, MIPC_T_CALL_ID, &x)) {
		a->call_id = (uint8_t)x;
	}
	(void)mipc_u32(p, n, MIPC_T_INTERFACE_ID, &a->interface_id);
	(void)mipc_u32(p, n, MIPC_T_TRANS_INTF_ID, &a->trans_intf_id);
	(void)mipc_u32(p, n, MIPC_T_IPV4_PREFIX, &a->prefix);
	(void)mipc_u32(p, n, MIPC_T_MTU, &a->mtu);
	if (mipc_find(p, n, MIPC_T_IPV4, &v, &l) && l >= 4) {
		memcpy(a->ipv4, v, 4);
		a->have_ip = true;
	}
	if (mipc_find(p, n, MIPC_T_IPV4_GW, &v, &l) && l >= 4) {
		memcpy(a->gw, v, 4);
	}
	if (mipc_find(p, n, MIPC_T_DNS1, &v, &l) && l >= 4) {
		memcpy(a->dns[0], v, 4);
	}
	if (mipc_find(p, n, MIPC_T_DNS2, &v, &l) && l >= 4) {
		memcpy(a->dns[1], v, 4);
	}
	return true;
}

/* every TLV as "id=value" (small ints as numbers, printable strings quoted, else the first bytes in hex) */
static size_t
mipc_dump(const uint8_t *p, uint32_t n, char *out, size_t cap)
{
	size_t o = 0;
	out[0] = 0;
#define DUMP(...) do { if (o < cap) { int k_ = snprintf(out + o, cap - o, __VA_ARGS__); o += k_ > 0 ? (size_t)k_ : 0; } } while (0)
	for (uint32_t i = 0; i + 4 <= n;) {
		uint16_t t = mipc_get16(p + i), l = mipc_get16(p + i + 2);
		if (i + 4 + l > n) {
			DUMP(" [truncated]");
			break;
		}
		const uint8_t *v = p + i + 4;
		bool str = l >= 2 && v[l - 1] == 0;
		for (uint16_t k = 0; str && k + 1 < l; k++) {
			str = v[k] >= 0x20 && v[k] < 0x7f;
		}
		if (l == 1) {
			DUMP(" %04x=%u", t, v[0]);
		} else if (l == 2) {
			DUMP(" %04x=%u", t, mipc_get16(v));
		} else if (l == 4 && (t & 0x8000)) {
			DUMP(" %04x=%u.%u.%u.%u", t, v[0], v[1], v[2], v[3]);     /* addresses */
		} else if (l == 4) {
			DUMP(" %04x=%u", t, mipc_get32(v));
		} else if (str) {
			DUMP(" %04x=\"%s\"", t, (const char *)v);
		} else {
			DUMP(" %04x[%u]=", t, l);
			for (uint16_t k = 0; k < l && k < 24; k++) {
				DUMP("%02x", v[k]);
			}
			if (l > 24) {
				DUMP("..");
			}
		}
		i += (4u + l + 7) & ~7u;
	}
#undef DUMP
	return o < cap ? o : cap - 1;
}
/* MIPC_CODEC_END */

/* ---- transport: MIPC0 = TX 215 / RX 214 (ttyCMIPC0), queue 5; ttyCMIPC1 = 217/216 ---- */
#define MIPC_Q                  5
static uint32_t mipc_tx_ch = 215, mipc_rx_ch = 214;

static bool
mipc_is_rx(uint32_t ch)
{
	return ch == mipc_rx_ch;
}
static uint8_t mipc_slot = 1;
static uint8_t mipc_stream[16384];
static uint32_t mipc_slen;
static uint16_t mipc_txid = 0x100;
/* the one outstanding request */
static uint16_t mw_msg, mw_txid;
static volatile bool mw_done;
static uint8_t mw_payload[8192];
static uint32_t mw_plen;
static bool mipc_opened;
static LCK_GRP_DECLARE(mipc_grp, "mp_mipc");
static LCK_MTX_DECLARE(mipc_lock, &mipc_grp);
static uint8_t mipc_last_call = 0xff;

static void
mipc_log_frame(const char *dir, const struct mipc_frame *f)
{
	static char line[700];
	(void)mipc_dump(f->payload, f->plen, line, sizeof(line));
	printf("MD: MIPC%s %04x ps %u tx %u len %u:%s\n", dir, f->msg, f->ps, f->txid, f->plen, line);
}

/* from rings_poll: bytes of channel mipc_rx_ch */
static void
mipc_rx(const uint8_t *p, uint32_t n)
{
	if (n > sizeof(mipc_stream) - mipc_slen) {
		mipc_slen = 0;                  /* lost sync: start again */
		if (n > sizeof(mipc_stream)) {
			return;
		}
	}
	memcpy(mipc_stream + mipc_slen, p, n);
	mipc_slen += n;
	for (;;) {
		struct mipc_frame f;
		int32_t r = mipc_pop(mipc_stream, mipc_slen, &f);
		if (r == 0) {
			break;
		}
		uint32_t used = (uint32_t)(r < 0 ? -r : r);
		if (r > 0) {
			mipc_log_frame("<", &f);
			if (!mw_done && f.msg == mw_msg && f.txid == mw_txid && f.plen <= sizeof(mw_payload)) {
				memcpy(mw_payload, f.payload, f.plen);
				mw_plen = f.plen;
				__builtin_arm_dmb(0xf);
				mw_done = true;
			}
		}
		memmove(mipc_stream, mipc_stream + used, mipc_slen - used);
		mipc_slen -= used;
	}
}

/* send a frame and wait for the CNF (msg + 1, same txid); the payload in mw_payload; 0 or an errno */
static int
mipc_xfer(const uint8_t *frame, uint32_t len, uint32_t timeout_ms)
{
	struct mipc_frame f;
	if (!hs2_seen) {
		return ENXIO;
	}
	if (len == 0 || mipc_pop(frame, len, &f) != (int32_t)len) {
		return EINVAL;
	}
	mw_msg = MIPC_CNF(f.msg);
	mw_txid = f.txid;
	mw_done = false;
	mipc_log_frame(">", &f);
	if (ring_send_wait(MIPC_Q, mipc_tx_ch, 0, 0, frame, len) != 0) {
		return EIO;
	}
	for (uint32_t t = 0; t < timeout_ms / 10 && !mw_done; t++) {
		delay_for_interval(10, NSEC_PER_MSEC);
	}
	return mw_done ? 0 : ETIMEDOUT;
}

static uint8_t mipc_out[2048];

/* TEST then OPEN, once */
static int
mipc_open(void)
{
	struct mipc_buf b = { mipc_out, 0, sizeof(mipc_out), false };
	uint32_t res = 1;
	if (mipc_opened) {
		return 0;
	}
	int e = mipc_xfer(mipc_out, mipc_simple_req(&b, MIPC_TEST_REQ, 0xff, mipc_txid++, -1), 3000);
	if (e) {
		return e;
	}
	e = mipc_xfer(mipc_out, mipc_open_req(&b, mipc_txid++, "mapple"), 3000);
	if (!e && mipc_u32(mw_payload, mw_plen, MIPC_T_RESULT, &res) && res == 0) {
		mipc_opened = true;
		return 0;
	}
	return e ? e : EPROTO;
}

static void
fmt_ip(char *s, size_t n, const uint8_t *a)
{
	snprintf(s, n, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
}

/* DATA_ACT on the slot; on success pdp_ip0 up with the address (and a default route when asked) */
static char mipc_apn[100];
static uint8_t mipc_pdp = 1;
static bool mipc_route;

static void
mipc_data_thread(__unused void *arg, __unused wait_result_t w)
{
	struct mipc_buf b = { mipc_out, 0, sizeof(mipc_out), false };
	struct mipc_act a;
	char ip[16], d1[16], d2[16];
	lck_mtx_lock(&mipc_lock);
	int e = mipc_open();
	if (!e) {
		e = mipc_xfer(mipc_out, mipc_data_act_req(&b, mipc_slot, mipc_txid++, mipc_apn, "", "", mipc_pdp), 20000);
	}
	if (e || !mipc_parse_act(mw_payload, mw_plen, &a)) {
		printf("MD: MIPC data %s: failed (%d)\n", mipc_apn, e ? e : EPROTO);
	} else if (a.result != 0) {
		printf("MD: MIPC data %s: refused, result 0x%x%s\n", mipc_apn, a.result,
		    a.result == 0x001416D7u ? " (a call for this profile is already up: md mipc down)" : "");
	} else {
		mipc_last_call = a.call_id;
		fmt_ip(ip, sizeof(ip), a.ipv4);
		fmt_ip(d1, sizeof(d1), a.dns[0]);
		fmt_ip(d2, sizeof(d2), a.dns[1]);
		printf("MD: MIPC data %s: call %u on ccmni%u (trans %u), %s/%u gw %u.%u.%u.%u dns %s %s mtu %u\n", mipc_apn,
		    a.call_id, a.interface_id, a.trans_intf_id, ip, a.prefix, a.gw[0], a.gw[1], a.gw[2], a.gw[3], d1, d2, a.mtu);
		if (a.interface_id != 0) {
			printf("MD: MIPC data: the bearer is on ccmni%u; pdp_ip0 carries ccmni0 only (open item)\n",
			    a.interface_id);
		}
		if (a.have_ip) {
			uint32_t addr;
			memcpy(&addr, a.ipv4, 4);
			e = pdp_configure(addr, mipc_route, NULL);
			if (!e && a.mtu >= 576 && a.mtu <= DP_MTU) {
				ifnet_set_mtu(dp.ifp, a.mtu);
			}
			printf("MD: MIPC data: pdp_ip0 %s%s -> %d (DNS for userland: %s %s)\n", ip, mipc_route ? " + default route" : "",
			    e, d1, d2);
		}
	}
	lck_mtx_unlock(&mipc_lock);
	thread_terminate(current_thread());
}

/* "md mipc sim | reg | sig | radio [0|1] | imsi | calls | data APN [ip|ipv6|ipv4v6] [route] | down [ID] | slot N | ch 0|1 | raw MSGID" */
static void
mipc_link(const char *args)
{
	static char line[1400];
	struct mipc_buf b = { mipc_out, 0, sizeof(mipc_out), false };
	uint32_t len = 0;
	uint32_t wait_ms = 3000;
	while (*args == ' ') {
		args++;
	}
	if (md_mode < 2) {
		OUT("md mipc: needs mp_md=2\n");
		return;
	}
	if (strncmp(args, "slot ", 5) == 0) {
		mipc_slot = (uint8_t)strtol(args + 5, NULL, 0);
		OUT("mipc: requests now go to ps %u\n", mipc_slot);
		return;
	}
	if (strncmp(args, "ch ", 3) == 0) {
		int c = (int)strtol(args + 3, NULL, 0);
		mipc_tx_ch = 215 + 2 * (uint32_t)c;
		mipc_rx_ch = 214 + 2 * (uint32_t)c;
		mipc_opened = false;
		OUT("mipc: ttyCMIPC%d (tx %u rx %u)\n", c, mipc_tx_ch, mipc_rx_ch);
		return;
	}
	if (strncmp(args, "data ", 5) == 0) {
		const char *a = args + 5, *sp = strchr(a, ' ');
		size_t n = sp ? (size_t)(sp - a) : strlen(a);
		if (n == 0 || n >= sizeof(mipc_apn)) {
			OUT("md mipc data APN [ip|ipv6|ipv4v6] [route]\n");
			return;
		}
		memcpy(mipc_apn, a, n);
		mipc_apn[n] = 0;
		mipc_pdp = strnstr(args, "ipv4v6", 128) ? 3 : strnstr(args, "ipv6", 128) ? 2 : 1;
		mipc_route = strnstr(args, "route", 128) != NULL;
		thread_t t;
		if (kernel_thread_start(mipc_data_thread, NULL, &t) == KERN_SUCCESS) {
			thread_deallocate(t);
		}
		OUT("mipc data %s (pdp %u, slot %u): started, result in the log (MD: MIPC data ...)\n", mipc_apn, mipc_pdp,
		    mipc_slot);
		return;
	}
	lck_mtx_lock(&mipc_lock);
	int e = mipc_open();
	if (e) {
		lck_mtx_unlock(&mipc_lock);
		OUT("mipc: open failed (%d)%s\n", e, hs2_seen ? "" : ": the MD is not ready (no HS2)");
		return;
	}
	if (strncmp(args, "sim", 3) == 0) {
		len = mipc_simple_req(&b, MIPC_SIM_STATUS_REQ, mipc_slot, mipc_txid++, 1);
	} else if (strncmp(args, "imsi", 4) == 0) {
		len = mipc_simple_req(&b, MIPC_SIM_IMSI_REQ, mipc_slot, mipc_txid++, -1);
	} else if (strncmp(args, "reg", 3) == 0) {
		len = mipc_simple_req(&b, MIPC_NW_GET_PS_REQ, mipc_slot, mipc_txid++, -1);
	} else if (strncmp(args, "cs", 2) == 0) {
		len = mipc_simple_req(&b, MIPC_NW_GET_CS_REQ, mipc_slot, mipc_txid++, -1);
	} else if (strncmp(args, "sig", 3) == 0) {
		len = mipc_simple_req(&b, MIPC_NW_GET_SIGNAL_REQ, mipc_slot, mipc_txid++, -1);
	} else if (strncmp(args, "radio", 5) == 0) {
		if (args[5] == ' ') {
			len = mipc_simple_req(&b, MIPC_NW_SET_RADIO_REQ, mipc_slot, mipc_txid++, (int)strtol(args + 6, NULL, 0));
			wait_ms = 10000;
		} else {
			len = mipc_simple_req(&b, MIPC_NW_GET_RADIO_REQ, mipc_slot, mipc_txid++, -1);
		}
	} else if (strncmp(args, "calls", 5) == 0) {
		len = mipc_simple_req(&b, 0x020f, mipc_slot, mipc_txid++, -1);
	} else if (strncmp(args, "down", 4) == 0) {
		uint8_t id = args[4] == ' ' ? (uint8_t)strtol(args + 5, NULL, 0) : mipc_last_call;
		len = mipc_data_deact_req(&b, mipc_slot, mipc_txid++, id);
		wait_ms = 5000;
	} else if (strncmp(args, "raw ", 4) == 0) {
		len = mipc_simple_req(&b, (uint16_t)strtol(args + 4, NULL, 0), mipc_slot, mipc_txid++, -1);
	} else {
		lck_mtx_unlock(&mipc_lock);
		OUT("md mipc sim | imsi | reg | cs | sig | radio [0|1] | calls | data APN [ip|ipv6|ipv4v6] [route] | down [ID] | "
		    "slot N | ch 0|1 | raw MSGID\n");
		return;
	}
	e = mipc_xfer(mipc_out, len, wait_ms);
	if (e) {
		OUT("mipc: %d\n", e);
	} else {
		(void)mipc_dump(mw_payload, mw_plen, line, sizeof(line));
		OUT("mipc cnf %04x:%s\n", mw_msg, line);
		if (strncmp(args, "sim", 3) == 0) {
			OUT("  (SIM_STATUS: 0100 status, 010f/0111 card/uicc state, 0103-0109 PIN/app, 810a ATR, 810b ICCID, 810c EID)\n");
		} else if (strncmp(args, "reg", 3) == 0) {
			OUT("  (NW_GET_PS: 0104 = the PS registration struct (stat, lac/tac, cell id, act ...), as RmmNw reads it)\n");
		} else if (strncmp(args, "sig", 3) == 0) {
			OUT("  (NW_GET_SIGNAL: 010a type, 010b/010c GSM/UMTS, 010d LTE, 010e NR, 0111 more: raw structs)\n");
		}
	}
	lck_mtx_unlock(&mipc_lock);
}
