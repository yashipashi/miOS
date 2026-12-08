#pragma once
#include <signal.h>
#include <stdint.h>
struct signalfd_siginfo { uint32_t ssi_signo; uint8_t pad[124]; };
static inline int signalfd(int fd, const sigset_t *m, int f) { (void)fd; (void)m; (void)f; return -1; }
