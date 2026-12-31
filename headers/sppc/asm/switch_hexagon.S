// The context switch for the Hexagon calling convention (Linux hexagon, whose
// libc is musl). Saves r16-r27, r30 (the frame pointer), r31 (the return
// address) and usr, which holds the floating-point rounding mode, in a 64-byte
// frame on the current stack, stores the stack pointer (r29) through the first
// argument (r0), loads the next one from the second (r1), and restores the same
// block from there. The predicates, loop and vector registers are the caller's
// to save; ugp, the thread pointer, a switch within one thread leaves alone.

.text
  .p2align 4
  .globl _SPPC_GT_SWITCH
  // Global so the runtime can call it, hidden so it never leaves the library.
  .hidden _SPPC_GT_SWITCH
  .type  _SPPC_GT_SWITCH, @function

_SPPC_GT_SWITCH:
  { r29 = add(r29, #-64)
    r2 = usr }
  memd(r29 + #0) = r17:16
  memd(r29 + #8) = r19:18
  memd(r29 + #16) = r21:20
  memd(r29 + #24) = r23:22
  memd(r29 + #32) = r25:24
  memd(r29 + #40) = r27:26
  memd(r29 + #48) = r31:30
  memw(r29 + #56) = r2

  memw(r0 + #0) = r29
  r29 = memw(r1 + #0)

  r2 = memw(r29 + #56)
  usr = r2
  r31:30 = memd(r29 + #48)
  r27:26 = memd(r29 + #40)
  r25:24 = memd(r29 + #32)
  r23:22 = memd(r29 + #24)
  r21:20 = memd(r29 + #16)
  r19:18 = memd(r29 + #8)
  r17:16 = memd(r29 + #0)
  { r29 = add(r29, #64)
    jumpr r31 }

  .size _SPPC_GT_SWITCH, . - _SPPC_GT_SWITCH

// No executable stack wanted.
.section .note.GNU-stack,"",@progbits
