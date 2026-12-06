/* Regenerate U3KdProbePayload.c from this position-independent payload.
 * The installer patches instructions at 0x3c/0x40 and RVA slots at 0x128.
 * OutputString is called exactly once: x0 and x15 are volatile across it.
 */
.text
.balign 4
.global u3_kd_failure_probe
u3_kd_failure_probe:
  sub sp, sp, #0x120
  stp x0, x1, [sp]
  stp x2, x3, [sp, #0x10]
  stp x4, x5, [sp, #0x20]
  stp x6, x7, [sp, #0x30]
  stp x19, x20, [sp, #0x40]
  stp x21, x22, [sp, #0x50]
  stp x23, x24, [sp, #0x60]
  stp x25, x26, [sp, #0x70]
  stp x27, x28, [sp, #0x80]
  stp x29, x30, [sp, #0x90]
  stp d8, d9, [sp, #0xa0]
  stp d10, d11, [sp, #0xb0]
  stp d12, d13, [sp, #0xc0]
  stp d14, d15, [sp, #0xd0]
  mov w19, #0xcdfc
  movk w19, #1, lsl #16
  sub x19, x30, x19
  adr x9, probe_message
  add x10, sp, #0xe0
  mov x11, #27
1:
  ldrh w12, [x9], #2
  strh w12, [x10], #2
  subs x11, x11, #1
  b.ne 1b
  ldr w9, [sp, #0x18]
  add x10, sp, #0xee
  bl hex_word
  ldr w9, [sp, #0x20]
  add x10, sp, #0x100
  bl hex_word
  adr x9, probe_slots
  ldr x0, [x9]
  add x0, x0, x19
  ldr x0, [x0]
  cbz x0, output_done
  ldr x20, [x9, #8]
  add x20, x20, x19
  nop /* Keep existing installer offsets; no volatile loop counter. */
  add x1, sp, #0xe0
  blr x20
  nop
  nop /* Never re-enter OutputString with its return status in x0. */
output_done:
  adr x9, probe_slots
  ldr x9, [x9, #16]
  add x9, x9, x19
  ldp x0, x1, [sp]
  ldp x2, x3, [sp, #0x10]
  ldp x4, x5, [sp, #0x20]
  ldp x6, x7, [sp, #0x30]
  ldp x19, x20, [sp, #0x40]
  ldp x21, x22, [sp, #0x50]
  ldp x23, x24, [sp, #0x60]
  ldp x25, x26, [sp, #0x70]
  ldp x27, x28, [sp, #0x80]
  ldp x29, x30, [sp, #0x90]
  ldp d8, d9, [sp, #0xa0]
  ldp d10, d11, [sp, #0xb0]
  ldp d12, d13, [sp, #0xc0]
  ldp d14, d15, [sp, #0xd0]
  add sp, sp, #0x120
  br x9
hex_word:
  mov w11, #8
2:
  lsr w12, w9, #28
  cmp w12, #10
  add w13, w12, #0x30
  add w14, w12, #0x37
  csel w12, w13, w14, lo
  strh w12, [x10], #2
  lsl w9, w9, #4
  subs w11, w11, #1
  b.ne 2b
  ret
  nop
.org 0x128
probe_slots:
  .quad 0x232c28, 0x418b0, 0x10278
.org 0x140
probe_message:
  .hword 'U','3','K','D',':','F',' ','0','0','0','0','0','0','0','0',' ','0','0','0','0','0','0','0','0',13,10,0
