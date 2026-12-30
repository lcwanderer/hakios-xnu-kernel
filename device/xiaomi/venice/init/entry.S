// SPDX-License-Identifier: BSD-2-Clause-Patent
// Static arm64e Darwin PID 1 entry and raw Unix syscall ABI.
// No dynamic linker, startup objects, or dylib dependencies.
.text
.p2align 2
.globl _start
_start:
	mov	x9, sp
	and	x9, x9, #-16
	mov	sp, x9
	mov	x29, #0
	mov	x30, #0
	bl	_venice_init_v3
	// Only a non-PID-1 host probe can return here.
	mov	x16, #1
	svc	#0x80
1:	b	1b

// Darwin ARM64 Unix syscall ABI (up to 6 arguments).
// Returns non-negative syscall result, or -errno when carry is set.
// Leaf function: does not modify x30 or stack, valid under arm64e PAC ABI.
.p2align 2
.globl _venice_bsd6
_venice_bsd6:
	mov	x16, x0
	mov	x0, x1
	mov	x1, x2
	mov	x2, x3
	mov	x3, x4
	mov	x4, x5
	mov	x5, x6
	svc	#0x80
	cneg	x0, x0, cs
	ret
