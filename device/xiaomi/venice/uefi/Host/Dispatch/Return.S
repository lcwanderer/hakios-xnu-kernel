// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <AsmMacroLib.h>

// No access to peripherals or nonvolatile state. The caller restores its own
// original exception vectors, dedicated stack and system-register state.
ASM_FUNC (VeniceDispatchReturn)
  mov x4, x1
  mov x1, xzr
  mov x2, xzr
  mov x3, xzr
  movz x5, #0x3031
  movk x5, #0x5845, lsl #16
  movk x5, #0x4e44, lsl #32
  movk x5, #0x5645, lsl #48
  movz x16, #0xc780, lsl #16
  add x16, x16, #1, lsl #12
  dsb sy
  isb
  br x16
