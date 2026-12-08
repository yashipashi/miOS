// clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined test-wds-profiles.cc -o /tmp/test-wds-profiles
// Offline replay of CommCenter's per-call profile sequence against the virtual baseband's WDS profile store.
#include <cassert>
#include <cstdio>
#include <vector>
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/MT6855WDSProfiles.h"

typedef std::vector<uint8_t> Bytes;
static void tlv(Bytes &b, uint8_t type, Bytes v) { b.push_back(type); b.push_back(v.size() & 0xff); b.push_back(v.size() >> 8); b.insert(b.end(), v.begin(), v.end()); }
static Bytes s(const char *t) { return Bytes(t, t + strlen(t)); }

int main() {
	MT6855WdsProfiles st;
	unsigned family = 9, index = 0;
	// CommCenter's observed Create Profile: TLV 0x01 type 0 (3GPP), TLV 0x8f persistent = 0.
	Bytes c; tlv(c, 1, {0}); tlv(c, 0x8f, {0});
	assert(st.create(c.data(), 0, (unsigned)c.size(), family, index) == 0 && family == 0 && index == 1);
	assert(st.slot[0].pdp == 3 && !st.slot[0].apn[0]);
	// Modify Profile Settings with APN, PDP type IPv4v6, PAP, user, and an unknown TLV that is ignored.
	Bytes m; tlv(m, 1, {0, 1}); tlv(m, 0x14, s("internet.example")); tlv(m, 0x11, {3}); tlv(m, 0x1d, {1});
	tlv(m, 0x1b, s("user")); tlv(m, 0xa1, s("ignored"));
	assert(st.modify(m.data(), 0, (unsigned)m.size()) == 0);
	assert(!strcmp(st.find(0, 1)->apn, "internet.example") && st.find(0, 1)->auth == 1 && !strcmp(st.find(0, 1)->user, "user"));
	// Second profile (IPv6 context), then a full store.
	assert(st.create(c.data(), 0, (unsigned)c.size(), family, index) == 0 && index == 2);
	for (unsigned i = 3; i <= MT6855WdsProfiles::Slots; i++) assert(st.create(c.data(), 0, (unsigned)c.size(), family, index) == 0 && index == i);
	// Full: the oldest profile (index 1) is recycled.
	assert(st.create(c.data(), 0, (unsigned)c.size(), family, index) == 0 && index == 1 && !st.find(0, 1)->apn[0]);
	assert(st.modify(m.data(), 0, (unsigned)m.size()) == 0);
	assert(st.create(c.data(), 0, (unsigned)c.size(), family, index) == 0 && index == 2);
	// Delete frees the slot for reuse; deleting twice or a wrong family is an invalid profile.
	Bytes d; tlv(d, 1, {0, 2});
	assert(st.remove(d.data(), 0, (unsigned)d.size()) == 0);
	assert(st.remove(d.data(), 0, (unsigned)d.size()) == MT6855WdsProfiles::errExtendedInternal);
	assert(st.create(c.data(), 0, (unsigned)c.size(), family, index) == 0 && index == 2);   // the free slot first
	Bytes wrong; tlv(wrong, 1, {2, 1});
	assert(st.remove(wrong.data(), 0, (unsigned)wrong.size()) == MT6855WdsProfiles::errExtendedInternal);
	// Invalid input leaves the profile unchanged (atomic apply).
	Bytes bad; tlv(bad, 1, {0, 1}); tlv(bad, 0x14, s("other.example")); tlv(bad, 0x11, {7});
	assert(st.modify(bad.data(), 0, (unsigned)bad.size()) == MT6855WdsProfiles::errInvalidArg);
	assert(!strcmp(st.find(0, 1)->apn, "internet.example"));
	Bytes dup; tlv(dup, 1, {0, 1}); tlv(dup, 0x14, s("a")); tlv(dup, 0x14, s("b"));
	assert(st.modify(dup.data(), 0, (unsigned)dup.size()) == MT6855WdsProfiles::errMalformed);
	Bytes nul; tlv(nul, 1, {0, 1}); tlv(nul, 0x14, {'a', 0, 'b'});
	assert(st.modify(nul.data(), 0, (unsigned)nul.size()) == MT6855WdsProfiles::errMalformed);
	Bytes trunc = m; trunc.pop_back();
	assert(st.modify(trunc.data(), 0, (unsigned)trunc.size()) == MT6855WdsProfiles::errMalformed);
	// Create without a type, with 3GPP2, with a bad type.
	Bytes none; tlv(none, 0x8f, {0});
	assert(st.create(none.data(), 0, (unsigned)none.size(), family, index) == MT6855WdsProfiles::errMalformed);
	st.clear();
	Bytes cdma; tlv(cdma, 1, {1});
	assert(st.create(cdma.data(), 0, (unsigned)cdma.size(), family, index) == 0 && family == 1 && index == 1);   // stored, like Qualcomm
	Bytes bogus; tlv(bogus, 1, {3});
	assert(st.create(bogus.data(), 0, (unsigned)bogus.size(), family, index) == MT6855WdsProfiles::errInvalidArg);
	st.clear();
	Bytes epc; tlv(epc, 1, {2}); tlv(epc, 0x14, s("internet.example"));
	assert(st.create(epc.data(), 0, (unsigned)epc.size(), family, index) == 0 && family == 2 && index == 1);
	assert(!strcmp(st.find(2, 1)->apn, "internet.example") && !st.find(0, 1));
	std::puts("test-wds-profiles: all passed");
	return 0;
}
