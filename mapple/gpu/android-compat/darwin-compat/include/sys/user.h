// mapple android-compat (Darwin): bionic_page.h includes <sys/user.h> for PAGE_SIZE; arm64 Darwin pages are 16 KiB.
#pragma once
#ifndef PAGE_SIZE
#define PAGE_SIZE 16384
#endif
#ifndef PAGE_MASK
#define PAGE_MASK (~(PAGE_SIZE - 1))
#endif
