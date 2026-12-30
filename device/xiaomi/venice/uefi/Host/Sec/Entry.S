// SPDX-License-Identifier: BSD-2-Clause-Patent
// x0 FDT, x1 FD base, x2 caller-owned span. Nonzero x3 is inspection-only.
// No framebuffer, cache control, MMU or platform registers are written.
#include <AsmMacroLib.h>

ASM_FUNC (_ModuleEntryPoint)
  cbz x3, .Lpark
  movz x9, #0xc780, lsl #16
  add x9, x9, #1, lsl #12
  cmp x3, x9
  b.ne .Lpark
.Lcheck:
  mov x4, #1
  movz x9, #0xc7a0, lsl #16
  cmp x1, x9
  b.ne .Lreturn
  movz x10, #0x850, lsl #16
  cmp x2, x10
  b.ne .Lreturn
  add x11, x9, x10
  adr x12, ASM_PFX (_ModuleEntryPoint)
  sub x12, x12, x9
  cmp x12, #0x40, lsl #12
  b.hs .Lreturn
  mov x4, #2
  cbz x0, .Lreturn
  tst x0, #7
  b.ne .Lreturn
  // The original x0 blob must follow the complete relocated GKI Image.
  movz x12, #0xd296, lsl #16
  cmp x0, x12
  b.lo .Lreturn
  movz x12, #0xd760, lsl #16
  cmp x0, x12
  b.hs .Lreturn
  // Verify the caller's own Image declaration before touching the extended area.
  sub x13, x3, #1, lsl #12
  ldr x14, [x13, #8]
  cbnz x14, .Lreturn
  ldr x14, [x13, #16]
  movz x15, #0xb16, lsl #16
  cmp x14, x15
  b.ne .Lreturn
  ldr x14, [x13, #24]
  cmp x14, #10
  b.ne .Lreturn
  ldr w14, [x13, #56]
  movz w15, #0x5241
  movk w15, #0x644d, lsl #16
  cmp w14, w15
  b.ne .Lreturn
  mov x4, #3
  mrs x12, CurrentEL
  cmp x12, #4
  b.ne .Lreturn
  mrs x12, sctlr_el1
  tbnz x12, #0, .Lreturn
  tbnz x12, #2, .Lreturn
  mrs x12, daif
  and x12, x12, #0x3c0
  cmp x12, #0x3c0
  b.ne .Lreturn
  mov x19, x0
  mov x20, x3
  mov x21, sp
  msr SPSel, #1
  isb
  // Validate on the BootShim's existing low scratch stack. Its saved state
  // ends before 0xc7820000 and the later FDT copy starts at 0xc7840000.
  movz x12, #0xc784, lsl #16
  mov sp, x12
  bl ASM_PFX (VeniceValidate)
  cmp w0, #0
  cset x4, eq
  lsl x4, x4, #2
  mov x0, x19
  mov x3, x20
  cbnz x4, .Lrestore
  movz x11, #0xcff0, lsl #16
  mov sp, x11
  movz x12, #0xc781, lsl #16
  str x19, [x12, #16]
  bl ASM_PFX (VenicePrePi)
  mov x0, x19
  mov x3, x20
  mov x4, #5
.Lrestore:
  mov sp, x21
.Lreturn:
  cbz x3, .Lpark
  movz x16, #0xc780, lsl #16
  add x16, x16, #1, lsl #12
  cmp x3, x16
  b.ne .Lpark
  mov x1, xzr
  mov x2, xzr
  mov x3, xzr
  movz x5, #0x3031
  movk x5, #0x5845, lsl #16
  movk x5, #0x4e44, lsl #32
  movk x5, #0x5645, lsl #48
  dsb sy
  isb
  br x16
.Lpark:
  wfe
  b .Lpark
