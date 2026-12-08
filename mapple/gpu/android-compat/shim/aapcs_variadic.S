// SPDX-License-Identifier: GPL-3.0-or-later
// Variadic entry points as ELF (AAPCS64) callers expect them.
//
// An AAPCS64 caller passes variadic arguments in x0-x7 / q0-q7 like named ones; a Darwin arm64 variadic callee
// reads them from the stack. So each bionic variadic import gets this trampoline: it spills x0-x7 and q0-q7,
// builds an AAPCS64 va_list (struct aapcs_va_list in acompat.h) and calls a normal Darwin function
// impl(named args..., aapcs_va_list *ap).
//
// Frame: [sp+0,32) va_list, [sp+32,160) q0-q7, [sp+160,224) x0-x7; x29 = sp+224, caller's stacked args at x29+16.

.macro AAPCS_VARIADIC name, impl, nfixed
	.text
	.globl \name
	.p2align 2
\name:
	stp	x29, x30, [sp, #-16]!
	mov	x29, sp
	sub	sp, sp, #224
	stp	x0, x1, [sp, #160]
	stp	x2, x3, [sp, #176]
	stp	x4, x5, [sp, #192]
	stp	x6, x7, [sp, #208]
	stp	q0, q1, [sp, #32]
	stp	q2, q3, [sp, #64]
	stp	q4, q5, [sp, #96]
	stp	q6, q7, [sp, #128]
	add	x9, x29, #16
	str	x9, [sp, #0]          // __stack
	add	x9, sp, #224
	str	x9, [sp, #8]          // __gr_top
	add	x9, sp, #160
	str	x9, [sp, #16]         // __vr_top
	mov	w9, #(8 * \nfixed - 64)
	str	w9, [sp, #24]         // __gr_offs
	mov	w9, #-128
	str	w9, [sp, #28]         // __vr_offs
	mov	x\nfixed, sp
	bl	\impl
	mov	sp, x29
	ldp	x29, x30, [sp], #16
	ret
.endm

// name                         implementation                 named GP args
AAPCS_VARIADIC _bionic_printf,          _bionic_vprintf_p,          1
AAPCS_VARIADIC _bionic_fprintf,         _bionic_vfprintf_p,         2
AAPCS_VARIADIC _bionic_sprintf,         _bionic_vsprintf_p,         2
AAPCS_VARIADIC _bionic_snprintf,        _bionic_vsnprintf_p,        3
AAPCS_VARIADIC _bionic_sscanf,          _bionic_vsscanf_p,          2
AAPCS_VARIADIC _bionic_swprintf,        _bionic_vswprintf_p,        3
AAPCS_VARIADIC _bionic_syslog,          _bionic_vsyslog_p,          2
AAPCS_VARIADIC _bionic_open,            _bionic_open_p,             2
AAPCS_VARIADIC _bionic_fcntl,           _bionic_fcntl_p,            2
AAPCS_VARIADIC _bionic_ioctl,           _bionic_ioctl_p,            2
AAPCS_VARIADIC _bionic___android_log_print, _bionic_android_log_vprint_p, 3
AAPCS_VARIADIC _bionic_execl,           _bionic_execl_p,            2
AAPCS_VARIADIC _bionic_MTKLogPrintf,     _bionic_MTKLogPrintf_p,     5
