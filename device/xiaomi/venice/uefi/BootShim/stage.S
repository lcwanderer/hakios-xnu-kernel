/* Linux arm64 Image -> VeniceBoard inspection entry -> original GKI.
 * The linked FD never receives the normal (x3==0) boot selector. */
.section .text.head, "ax"
.global _start
_start:
    b enter
    nop
    .quad 0, IMAGE_BYTES, 10
    .quad 0, 0, 0
    .ascii "ARM\x64"
    .long 0
enter:
    adr x19, _start
    movz x9, #0xc780, lsl #16
    cmp x19, x9
    b.ne chain
    orr x9, x1, x2
    orr x9, x9, x3
    cbnz x9, chain
    cbz x0, chain
    tst x0, #7
    b.ne chain
    mrs x9, CurrentEL
    cmp x9, #4
    b.ne chain
    mrs x5, sctlr_el1
    tbnz x5, #0, chain
    tbnz x5, #2, chain
    mrs x6, daif
    and x9, x6, #0x3c0
    cmp x9, #0x3c0
    b.ne chain
    /* Reject FDT outside the measured high window before calling SEC. */
    movz x9, #0xd296, lsl #16
    cmp x0, x9
    b.lo chain
    movz x9, #0xd760, lsl #16
    cmp x0, x9
    b.hs chain
    add x12, x19, #0x18000
    mov x13, sp
    mrs x14, vbar_el1
    mrs x15, tpidr_el0
    stp x0, x13, [x12, #48]
    stp x14, x15, [x12, #64]
    stp x5, x6, [x12, #80]
    mrs x13, cntfrq_el0
    mrs x14, mpidr_el1
    stp x13, x14, [x12, #96]
    /* DXE temporarily uses both EL1 stacks. Preserve the two caller values. */
    mrs x13, SPSel
    msr SPSel, #1
    mov x14, sp
    mrs x15, sp_el0
    stp x13, x14, [x12, #112]
    str x15, [x12, #128]
    adr x9, vectors
    msr vbar_el1, x9
    isb
    add x1, x19, #0x200000
    mov x2, #0x8500000
    adr x3, returned
    br x1
chain:
    adr x19, _start
    mov x1, xzr
    mov x2, xzr
    mov x3, xzr
    dsb sy
    isb
    mov x16, #GKI_AT
    add x16, x19, x16
    br x16
.balign 2048
vectors:
.rept 16
    b local_fault
    .space 124
.endr
.org 0x1000
.global returned
returned:
    adr x19, _start
    add x12, x19, #0x18000
    stp x4, x5, [x12]
    str x0, [x12,#16]
    b restore
local_fault:
    adr x19, _start
    add x12, x19, #0x18000
    mrs x7, esr_el1
    mrs x8, elr_el1
    mrs x9, far_el1
    stp x7, x8, [x12,#24]
    str x9, [x12,#40]
restore:
    ldp x0, x21, [x12,#48]
    ldp x14, x15, [x12,#64]
    ldp x5, x6, [x12,#80]
    ldp x3, x4, [x12,#96]
    msr SPSel, #1
    ldp x10, x11, [x12, #112]
    ldr x13, [x12, #128]
    msr sp_el0, x13
    mov sp, x11
    cbnz x10, 1f
    msr SPSel, #0
1:
    msr vbar_el1, x14
    msr tpidr_el0, x15
    msr daif, x6
    isb
    mov x1, x19
    mov x2, #1
    add x9, x19, #0x40000
    mov sp, x9
    bl venice_stamp
    mov sp, x21
    b chain
