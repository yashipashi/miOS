/*
 * bsd/dev/mios_safeline.h: a safe boot's line back to the payload's, as mtkloader's safe_boot_args changes it.
 *   cc -Wall tools/mios_safeline_test.c -o safeline_test && ./safeline_test
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../bsd/dev/mios_safeline.h"

/* mtkloader: safe_boot_args, then the thermal argument */
static void
safe(const char *payload, const char *after, char *out)
{
	char line[MIOS_SAFELINE_MAX];
	snprintf(line, sizeof(line), "%s" MIOS_SAFELINE_ADDED, payload);
	for (char *p = line; *p; p++) {
		if (p != line && p[-1] != ' ') {
			continue;
		}
		if (!strncmp(p, "mi_gpu=2", 8) && (p[8] == ' ' || !p[8])) {
			p[7] = '1';
		}
		if (!strncmp(p, "mi_wifi_steps=", 14) && p[14] >= '0' && p[14] <= '9') {
			p[14] = '0';
		}
		if (!strncmp(p, "mi_bt_steps=", 12) && p[12] >= '0' && p[12] <= '9') {
			p[12] = '0';
		}
	}
	snprintf(out, MIOS_SAFELINE_MAX, "%s%s", line, after);
}

static void
check(const char *payload)
{
	const char *after = " mi_lvts_golden=1234 mi_lvts_r=r1.2.3";
	char normal[MIOS_SAFELINE_MAX], running[MIOS_SAFELINE_MAX], out[MIOS_SAFELINE_MAX];
	snprintf(normal, sizeof(normal), "%s%s", payload, after);
	safe(payload, after, running);
	assert(mios_safeline_payload(running, mios_safeline_hash(normal), out, sizeof(out)));
	assert(strcmp(out, normal) == 0);
	assert(!mios_safeline_payload(running, mios_safeline_hash("another payload"), out, sizeof(out)));
}

int
main(void)
{
	char out[MIOS_SAFELINE_MAX];
	check("rootrw=1 mi_gpu=2 mi_wifi_steps=5 mi_bt_steps=2 mi_ufsrw=1");
	check("rootrw=1 mi_gpu=1 mi_wifi_steps=0 mi_mem4g=1");
	check("rootrw=1 mi_bt_steps=9");
	check("rootrw=1");
	check("mi_gpu=2 mi_gpu=2 mi_wifi_steps=7 xmp_bt_steps=3");
	assert(!mios_safeline_payload("rootrw=1 mi_gpu=1", mios_safeline_hash("rootrw=1 mi_gpu=2"), out, sizeof(out)));
	printf("safeline_test: ok\n");
	return 0;
}
