/* The devonn LK DT supplements Motorola's base DT with the GPUEB shared
 * reservation. Trust a layout only if the device's assigned range and the
 * explicit no-map reservation agree. This code never touches the reservation. */
#include "gpueb.h"

typedef const uint8_t *bytes;
struct prop {
	bytes data;
	uint32_t len;
};
struct node {
	bytes props;
	uint32_t len;
};
struct tree {
	bytes strings;
	uint32_t strings_len;
	struct node gpu, reservation;
};
static uint32_t be32(bytes p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint64_t be64(bytes p)
{
	return (uint64_t)be32(p) << 32 | be32(p + 4);
}
static uint32_t strsize(bytes p, uint32_t limit)
{
	for (uint32_t i = 0; i < limit; i++)
		if (!p[i])
			return i + 1;
	return 0;
}
static int equal(bytes p, uint32_t n, const char *s)
{
	uint32_t i;
	for (i = 0; i < n && s[i] && p[i] == (uint8_t)s[i]; i++) {
	}
	return i < n && !s[i] && !p[i] && i + 1 == n;
}
static struct prop prop(const struct tree *t, const struct node *n, const char *key)
{
	struct prop found = {0, 0};
	for (uint32_t i = 0; n->len - i >= 4;) {
		bytes p = n->props + i;
		uint32_t token = be32(p);
		if (token == 4) {
			i += 4;
			continue;
		}
		if (token != 3 || n->len - i < 12)
			break;
		uint32_t size = be32(p + 4), name = be32(p + 8);
		if (size > n->len - i - 12 || name >= t->strings_len)
			break;
		uint32_t len = strsize(t->strings + name, t->strings_len - name);
		if (equal(t->strings + name, len, key)) {
			if (found.data)
				return (struct prop){0, 0};
			found = (struct prop){p + 12, size};
		}
		i += 12 + ((size + 3) & ~3u);
	}
	return found;
}
static int str_is(const struct tree *t, const struct node *n, const char *key, const char *value)
{
	struct prop p = prop(t, n, key);
	return p.data && equal(p.data, p.len, value);
}
static uint32_t number(const struct tree *t, const struct node *n, const char *key)
{
	struct prop p = prop(t, n, key);
	return p.len == 4 ? be32(p.data) : 0;
}
static uint64_t big_number(const struct tree *t, const struct node *n, const char *key)
{
	struct prop p = prop(t, n, key);
	return p.len == 8 ? be64(p.data) : 0;
}
static int locate(bytes b, uint32_t available, struct tree *t)
{
	if (available < 40 || be32(b) != 0xd00dfeed)
		return 0;
	uint32_t total = be32(b + 4), off = be32(b + 8), names = be32(b + 12);
	uint32_t ns = be32(b + 32), size = be32(b + 36);
	if (total > available || total > (2u << 20) || off < 40 || off > total || size > total - off ||
	    names < off + size || names > total || ns > total - names)
		return 0;
	t->strings = b + names;
	t->strings_len = ns;
	bytes p = b + off;
	uint32_t depth = 0, parent = 0, start[3] = {0};
	int saw_root = 0;
	for (uint32_t i = 0; size - i >= 4;) {
		uint32_t tok = be32(p + i);
		i += 4;
		if (tok == 1) {
			uint32_t n = strsize(p + i, size - i);
			if (!n || ((n + 3) & ~3u) > size - i || depth >= 64)
				return 0;
			depth++;
			if (depth == 1 && (n != 1 || saw_root++))
				return 0;
			if (depth == 2)
				parent = equal(p + i, n, "soc")		      ? 1
					 : equal(p + i, n, "reserved-memory") ? 2
									      : 0;
			i += (n + 3) & ~3u;
			if (depth <= 3)
				start[depth - 1] = i;
		} else if (tok == 2) {
			if (!depth)
				return 0;
			if (depth == 3 && parent) {
				struct node n = {p + start[2], i - 4 - start[2]};
				if (parent == 1 && str_is(t, &n, "compatible", "mediatek,gpueb")) {
					if (t->gpu.props)
						return 0;
					t->gpu = n;
				}
				if (parent == 2 && str_is(t, &n, "compatible", "mediatek,me_GPUEB_SHARED")) {
					if (t->reservation.props)
						return 0;
					t->reservation = n;
				}
			} else if (depth == 2 && parent) {
				struct node n = {p + start[1], i - 4 - start[1]};
				struct prop ranges = prop(t, &n, "ranges");
				if (number(t, &n, "#address-cells") != 2 ||
				    number(t, &n, "#size-cells") != 2 || !ranges.data || ranges.len)
					return 0;
			}
			depth--;
		} else if (tok == 3) {
			if (!depth || size - i < 8)
				return 0;
			uint32_t n = be32(p + i), name = be32(p + i + 4);
			i += 8;
			if (n > size - i || ((n + 3) & ~3u) > size - i || name >= ns ||
			    !strsize(b + names + name, ns - name))
				return 0;
			i += (n + 3) & ~3u;
		} else if (tok == 9) {
			return depth == 0 && t->gpu.props && t->reservation.props;
		} else if (tok != 4)
			return 0;
	}
	return 0;
}
static int take_name(struct prop *list, struct prop *s)
{
	if (!list->len)
		return 0;
	uint32_t n = strsize(list->data, list->len);
	if (n <= 1)
		return 0;
	*s = (struct prop){list->data, n};
	list->data += n;
	list->len -= n;
	return 1;
}
static int memory_layout(const struct tree *t, struct gpueb_resources *r)
{
	struct prop reserved = prop(t, &t->reservation, "reg"), nomap = prop(t, &t->reservation, "no-map");
	r->region = big_number(t, &t->gpu, "gpueb_mem_addr");
	r->region_size = big_number(t, &t->gpu, "gpueb_mem_size");
	if (reserved.len != 16 || !nomap.data || nomap.len || prop(t, &t->reservation, "reusable").data ||
	    r->region < 0x40000000 || (r->region & 4095) || !r->region_size || r->region > UINT32_MAX ||
	    r->region_size > 0x100000000ULL - r->region || be64(reserved.data) != r->region ||
	    be64(reserved.data + 8) != r->region_size)
		return 0;
	struct prop table = prop(t, &t->gpu, "gpueb_mem_table");
	struct prop names = prop(t, &t->gpu, "gpueb_mem_name_table");
	if (!table.len || table.len % 8)
		return 0;
	uint64_t used = 0;
	for (uint32_t i = 0; i < table.len; i += 8) {
		uint32_t id = be32(table.data + i), n = be32(table.data + i + 4);
		struct prop name;
		if (id != i / 8 || !n || n > r->region_size - used || !take_name(&names, &name))
			return 0;
		if (equal(name.data, name.len, "MEM_ID_SECGPU")) {
			if (r->staging_size)
				return 0;
			r->staging_base = r->region + used;
			r->staging_size = n;
		} else if (equal(name.data, name.len, "MEM_ID_GPUFREQ")) {
			if (r->freq_size)
				return 0;
			r->freq_base = r->region + used;
			r->freq_size = n;
		}
		used += n;
	}
	return !names.len && r->freq_size && r->staging_size;
}
static int bank_index(const struct prop *n)
{
	if (equal(n->data, n->len, "mbox0_base"))
		return GPUEB_MBOX;
	if (equal(n->data, n->len, "mbox0_set"))
		return GPUEB_SET;
	if (equal(n->data, n->len, "mbox0_clr"))
		return GPUEB_CLEAR;
	if (equal(n->data, n->len, "mbox0_send"))
		return GPUEB_SEND_STATUS;
	if (equal(n->data, n->len, "mbox0_recv"))
		return GPUEB_RECV_STATUS;
	return -1;
}
static int mailbox(const struct tree *t, struct gpueb_resources *r)
{
	struct prop regs = prop(t, &t->gpu, "reg"), names = prop(t, &t->gpu, "reg-names");
	if (number(t, &t->gpu, "mbox_count") != 1 || number(t, &t->gpu, "slot_size") != 4 ||
	    number(t, &t->gpu, "mbox_size") != 160 || !regs.len || regs.len % 16)
		return 0;
	for (uint32_t i = 0; i < regs.len; i += 16) {
		struct prop name;
		if (!take_name(&names, &name))
			return 0;
		int index = bank_index(&name);
		if (index < 0)
			continue;
		uint64_t addr = be64(regs.data + i), size = be64(regs.data + i + 8);
		/* Restrict to devonn's fixed mailbox peripheral aperture independently
		 * of DT input. The RISC-V SRAM and other registers aren't mapped. */
		uint64_t expected = gpueb_mailbox_address((unsigned)index);
		if (addr != expected || size != (index == GPUEB_MBOX ? 640 : 4) || r->io[index])
			return 0;
		r->io[index] = addr;
	}
	if (names.len)
		return 0;
	for (int i = 0; i < GPUEB_REG_COUNT; i++)
		if (!r->io[i])
			return 0;
	uint32_t used = 0;
	for (int recv = 0; recv <= 1; recv++) {
		struct prop table = prop(t, &t->gpu, recv ? "recv_table" : "send_table");
		names = prop(t, &t->gpu, recv ? "recv_name_table" : "send_name_table");
		uint32_t stride = recv ? 16 : 12, seen = 0;
		if (!table.len || table.len % stride)
			return 0;
		for (uint32_t i = 0; i < table.len; i += stride) {
			struct prop n;
			uint32_t pin = be32(table.data + i), box = be32(table.data + i + 4),
				 words = be32(table.data + i + 8);
			if (!take_name(&names, &n) || pin >= 32 || (seen & (1u << pin)) || box || !words ||
			    words > 160 - used)
				return 0;
			seen |= 1u << pin;
			struct gpueb_channel *ch = equal(n.data, n.len, "IPI_ID_GPUFREQ")      ? &r->freq
						   : equal(n.data, n.len, "IPI_ID_SECURE_GPU") ? &r->secure
											       : 0;
			if (ch) {
				if (words != (ch == &r->freq ? 8u : 6u))
					return 0;
				if (recv) {
					if (ch->rx_slot || !ch->words || pin != ch->pin ||
					    be32(table.data + i + 12) != 1)
						return 0;
					ch->rx_slot = used;
				} else {
					if (ch->words)
						return 0;
					ch->pin = pin;
					ch->tx_slot = used;
					ch->words = words;
				}
			}
			used += words;
		}
		if (names.len)
			return 0;
	}
	return r->freq.rx_slot && r->secure.rx_slot;
}
int gpueb_resources_from_fdt(const void *tree, uint32_t available, struct gpueb_resources *out)
{
	struct tree t = {0};
	/* LK enters with the MMU off. Byte stores work for the boot page and
	 * keep this freestanding routine independent of a platform libc. */
	for (uint32_t i = 0; i < sizeof(*out); i++)
		((volatile uint8_t *)out)[i] = 0;
	if (!tree || !locate(tree, available, &t) || number(&t, &t.gpu, "gpueb-support") != 1 ||
	    !memory_layout(&t, out) || !mailbox(&t, out))
		return 0;
	out->magic = GPUEB_RECORD_MAGIC;
	return 1;
}
