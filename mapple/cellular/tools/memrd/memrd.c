// memrd: read another process's memory (debugging CommCenter's data-context state on the phone).
//   memrd PID base            load address of the main executable (ASLR slide = base - 0x100000000)
//   memrd PID ADDR [QWORDS]   QWORDS (default 16) 64-bit words from ADDR, 2 per line
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mach/mach.h>
#include <mach-o/dyld_images.h>
extern kern_return_t mach_vm_read_overwrite(vm_map_t, mach_vm_address_t, mach_vm_size_t, mach_vm_address_t, mach_vm_size_t *);
extern kern_return_t mach_vm_region_recurse(vm_map_t, mach_vm_address_t *, mach_vm_size_t *, natural_t *, vm_region_recurse_info_t, mach_msg_type_number_t *);
static int rd(task_t t, uint64_t a, void *buf, size_t n) {
	mach_vm_size_t got = 0;
	kern_return_t kr = mach_vm_read_overwrite(t, a, n, (mach_vm_address_t)buf, &got);
	return kr == KERN_SUCCESS && got == n ? 0 : -1;
}
int main(int argc, char **argv) {
	if (argc < 3) { fprintf(stderr, "usage: memrd PID base | memrd PID ADDR [QWORDS]\n"); return 2; }
	task_t t; kern_return_t kr = task_for_pid(mach_task_self(), atoi(argv[1]), &t);
	if (kr) { printf("task_for_pid: %d %s\n", kr, mach_error_string(kr)); return 1; }
	if (!strcmp(argv[2], "base")) {
		struct task_dyld_info di; mach_msg_type_number_t c = TASK_DYLD_INFO_COUNT;
		if (task_info(t, TASK_DYLD_INFO, (task_info_t)&di, &c)) { printf("task_info failed\n"); return 1; }
		struct dyld_all_image_infos aii; if (rd(t, di.all_image_info_addr, &aii, sizeof aii)) { printf("read aii failed\n"); return 1; }
		struct dyld_image_info ii; if (rd(t, (uint64_t)aii.infoArray, &ii, sizeof ii)) { printf("read infoArray failed\n"); return 1; }
		printf("base 0x%llx slide 0x%llx\n", (unsigned long long)ii.imageLoadAddress, (unsigned long long)ii.imageLoadAddress - 0x100000000ull);
		return 0;
	}
	if (!strcmp(argv[2], "find") && argc > 3) {	// memrd PID find VAL..: every aligned word equal to one of VAL in writable memory
		int nv = argc - 3; uint64_t v[64]; if (nv > 64) nv = 64;
		for (int i = 0; i < nv; i++) v[i] = strtoull(argv[3 + i], 0, 0);
		mach_vm_address_t addr = 0; mach_vm_size_t size; natural_t depth = 0; int hits = 0;
		for (;;) {
			struct vm_region_submap_info_64 info; mach_msg_type_number_t cnt = VM_REGION_SUBMAP_INFO_COUNT_64;
			if (mach_vm_region_recurse(t, &addr, &size, &depth, (vm_region_recurse_info_t)&info, &cnt)) break;
			if (info.is_submap) { depth++; continue; }
			if ((info.protection & VM_PROT_WRITE) && size <= (64ull << 20)) {
				uint64_t *buf = malloc(size);
				if (buf && !rd(t, addr, buf, size))
					for (size_t i = 0; i < size / 8; i++)
						for (int k = 0; k < nv; k++)
							if (buf[i] == v[k] && hits++ < 200) printf("%llx = %llx\n", (unsigned long long)(addr + i * 8), (unsigned long long)v[k]);
				free(buf);
			}
			addr += size;
		}
		printf("%d hits\n", hits); return 0;
	}
	uint64_t a = strtoull(argv[2], 0, 0); int n = argc > 3 ? atoi(argv[3]) : 16;
	if (n < 1 || n > 4096) n = 16;
	uint64_t *buf = calloc(n, 8);
	if (rd(t, a, buf, n * 8)) { printf("read 0x%llx failed\n", (unsigned long long)a); return 1; }
	for (int i = 0; i < n; i += 2) printf("%llx: %016llx %016llx\n", (unsigned long long)(a + i * 8), (unsigned long long)buf[i], i + 1 < n ? (unsigned long long)buf[i + 1] : 0ull);
	return 0;
}
