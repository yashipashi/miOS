#pragma once
#include <stdint.h>

/* Boot the MAPPLEPL payload found in the ABL ramdisk; returns only on error. */
const char *loader_boot(uintptr_t dtb);

#ifdef SHIM_APPENDED_PAYLOAD
/* The payload appended to this program's own image (lk-shim): its [start, end) once its header checks out; 0 if not.
 * The SoC file (mt6855.c) provides it. */
int shim_payload(uint64_t *start, uint64_t *end);
#endif
