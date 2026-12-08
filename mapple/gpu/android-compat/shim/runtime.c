// SPDX-License-Identifier: GPL-3.0-or-later
// Logging and crash reporting for android-compat. Crash reports name the ELF image and offset of the faulting
// PC through the linker's dladdr (android_dladdr), so they can be matched against the vendor disassembly.
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ucontext.h>

#include "acompat.h"

int acompat_verbose = -1;

void acompat_log(int level, const char *fmt, ...)
{
	if (acompat_verbose < 0) {
		const char *v = getenv("ACOMPAT_DEBUG");
		acompat_verbose = v ? atoi(v) : 0;
	}
	if (level > acompat_verbose)
		return;
	va_list ap;
	va_start(ap, fmt);
	fputs("[acompat] ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } adl_info;
extern int android_dladdr(const void *addr, void *info);

static void describe(uintptr_t a, char *buf, size_t n)
{
	adl_info i;
	memset(&i, 0, sizeof(i));
	if (a && android_dladdr((void *)a, &i) && i.dli_fname) {
		const char *b = strrchr(i.dli_fname, '/');
		if (i.dli_sname)
			snprintf(buf, n, "%s+0x%lx (%s+0x%lx)", b ? b + 1 : i.dli_fname, (unsigned long)(a - (uintptr_t)i.dli_fbase),
				 i.dli_sname, (unsigned long)(a - (uintptr_t)i.dli_saddr));
		else
			snprintf(buf, n, "%s+0x%lx", b ? b + 1 : i.dli_fname, (unsigned long)(a - (uintptr_t)i.dli_fbase));
	} else
		snprintf(buf, n, "%p (host)", (void *)a);
}

static void crash_handler(int sig, siginfo_t *si, void *uc_)
{
	ucontext_t *uc = uc_;
	char pc[256], lr[256];
	describe(uc->uc_mcontext->__ss.__pc, pc, sizeof(pc));
	describe(uc->uc_mcontext->__ss.__lr, lr, sizeof(lr));
	fprintf(stderr, "[acompat] signal %d at %s, lr %s, fault address %p\n", sig, pc, lr, si->si_addr);
	uintptr_t *fp = (uintptr_t *)uc->uc_mcontext->__ss.__fp;
	for (int i = 0; i < 10 && fp && !((uintptr_t)fp & 7); i++) {
		char d[256];
		describe(fp[1], d, sizeof(d));
		fprintf(stderr, "[acompat]   #%d %s\n", i, d);
		fp = (uintptr_t *)fp[0];
	}
	signal(sig, SIG_DFL);
}

void acompat_install_crash_handler(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = crash_handler;
	sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGILL, &sa, NULL);
	sigaction(SIGTRAP, &sa, NULL);
}
