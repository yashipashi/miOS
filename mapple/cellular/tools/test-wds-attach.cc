// clang++ -std=c++17 -Wall -Wextra -Werror test-wds-attach.cc -o /tmp/test-wds-attach
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/MT6855LTEAttach.h"

struct Result {
	std::vector<uint8_t> tlvs;
	void result(unsigned error) {
		tlvs = {2,4,0,static_cast<uint8_t>(!!error),0,static_cast<uint8_t>(error),0};
	}
	void str(unsigned type, const char *s) {
		tlvs.insert(tlvs.end(), {static_cast<uint8_t>(type),static_cast<uint8_t>(strlen(s)),0});
		tlvs.insert(tlvs.end(),s,s+strlen(s));
	}
	void u8(unsigned type, uint8_t value) {
		tlvs.insert(tlvs.end(),{static_cast<uint8_t>(type),1,0,value});
	}
};

static void check(std::string text, unsigned expected, int family = -1, bool failed = false, bool badInput = false)
{
	Result result;
	unsigned calls = 0;
	auto read = [&](const char *command, char *out, size_t capacity, int quiet) {
		assert(!strcmp(command,"AT+CEREG?;+EIAATTACH") && quiet);
		++calls;
		assert(text.size() < capacity);
		memcpy(out,text.c_str(),text.size()+1);
		return failed ? 1 : 0;
	};
	assert(mt6855::lteAttach::respond(result,badInput,read) == expected);
	assert(calls == (badInput ? 0u : 1u));
	std::vector<uint8_t> want = {2,4,0,static_cast<uint8_t>(!!expected),0,static_cast<uint8_t>(expected),0};
	if (!expected) {
		const char apn[] = "carrier.example";
		want.insert(want.end(),{0x10,sizeof(apn)-1,0});
		want.insert(want.end(),apn,apn+sizeof(apn)-1);
		want.insert(want.end(),{0x11,1,0,static_cast<uint8_t>(family)});
	}
	assert(result.tlvs == want);
}

int main()
{
	const std::string home = "\r\n+CEREG: 3,1,\"1234\",\"12345678\",7\r\n";
	const std::string roaming = "\r\n+CEREG: 3,5,\"1234\",\"12345678\",13\r\n";
	const std::string done = "OK\r\n";
	const std::string dual = "+EIAATTACH: carrier.example,2\r\n";
	const std::string empty = "+EIAATTACH:\r\n";
	check(home + "+EIAATTACH: carrier.example,0\r\n" + done,0,0);
	check(home + "+EIAATTACH: carrier.example,1\r\n" + done,0,1);
	check(roaming + dual + done,0,2);
	check(home + "+CGACT: 0,0\r\n" + dual + done,0,2); // attach precedes a host data session
	check(home + "+EIAATTACH: \"carrier.example\",2\r\n" + done,0,2);
	check(home + empty + done,0x4a);
	check(home + "+EIAATTACH: carrier.example,3\r\n" + done,0x4a);
	check(home + "+EIAATTACH: carrier.example,2,1\r\n" + done,0x4a);
	check(home + "+EIAATTACH: \"carrier.example,2\r\n" + done,0x4a);
	check(home + "+EIAATTACH: a..example,2\r\n" + done,0x4a);
	check(home + "+EIAATTACH: -bad.example,2\r\n" + done,0x4a);
	check(home + "+EIAATTACH: " + std::string(101,'x') + ",2\r\n" + done,0x4a);
	check(home + dual + dual + done,0x4a);
	check(home + dual,0x4a);
	check(home + dual + "+CME ERROR: 3\r\n" + done,0x4a);
	check(home + dual + done,0x4a,-1,true);
	check("+CEREG: 3,2\r\n" + dual + done,0x4a);
	check("+CEREG: 3,1,\"1234\",\"12345678\",2\r\n" + dual + done,0x4a);
	check("+CEREG: 3,1,\"1234\",\"12345678\",11\r\n" + dual + done,0x4a);
	check("+CEREG: 3,1\r\n" + dual + done,0x4a);
	check(dual + done,0x4a);
	check("",1,-1,false,true);
	mt6855::lteAttach::Parameters outcome = {};
	assert(mt6855::lteAttach::parse((home + empty + done).c_str(), outcome) && !outcome.apn[0]);
	assert(!mt6855::lteAttach::parse((home + dual + empty + done).c_str(), outcome));
	puts("WDS 0x0085 negotiated parameters, LTE validation and terminal-error replays passed");
}
