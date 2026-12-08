// SPDX-License-Identifier: GPL-3.0-or-later
// Android arm64 test library for C++ exceptions in ELF code under android-compat (built for
// aarch64-linux-android against Android's libc++.so; no NDK headers needed).
extern "C" int mapple_eh_local(int v)
{
	try {
		if (v)
			throw v * 2;
	} catch (int e) {
		return e + 1;   // v=20 -> 41
	}
	return 0;
}

extern "C" __attribute__((noinline)) int mapple_eh_thrower(int v)
{
	throw v + 100;
}

// cb is Darwin code that calls back into mapple_eh_thrower: the exception unwinds through a Mach-O frame
extern "C" int mapple_eh_cross(int (*cb)(int), int v)
{
	try {
		return cb(v);
	} catch (int e) {
		return e;   // v=5 -> 105
	}
}
