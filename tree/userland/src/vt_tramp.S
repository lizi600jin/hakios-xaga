.text
.align 2
.globl _vt_wrap_7
.align 2
_vt_wrap_7:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #7
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #7*8]
  br x16
.globl _vt_wrap_8
.align 2
_vt_wrap_8:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #8
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #8*8]
  br x16
.globl _vt_wrap_9
.align 2
_vt_wrap_9:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #9
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #9*8]
  br x16
.globl _vt_wrap_10
.align 2
_vt_wrap_10:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #10
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #10*8]
  br x16
.globl _vt_wrap_15
.align 2
_vt_wrap_15:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #15
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #15*8]
  br x16
.globl _vt_wrap_16
.align 2
_vt_wrap_16:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #16
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #16*8]
  br x16
.globl _vt_wrap_17
.align 2
_vt_wrap_17:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #17
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #17*8]
  br x16
.globl _vt_wrap_20
.align 2
_vt_wrap_20:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #20
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #20*8]
  br x16
.globl _vt_wrap_22
.align 2
_vt_wrap_22:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #22
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #22*8]
  br x16
.globl _vt_wrap_23
.align 2
_vt_wrap_23:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #23
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #23*8]
  br x16
.globl _vt_wrap_25
.align 2
_vt_wrap_25:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #25
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #25*8]
  br x16
.globl _vt_wrap_26
.align 2
_vt_wrap_26:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #26
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #26*8]
  br x16
.globl _vt_wrap_27
.align 2
_vt_wrap_27:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #27
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #27*8]
  br x16
.globl _vt_wrap_28
.align 2
_vt_wrap_28:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #28
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #28*8]
  br x16
.globl _vt_wrap_29
.align 2
_vt_wrap_29:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #29
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #29*8]
  br x16
.globl _vt_wrap_30
.align 2
_vt_wrap_30:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #30
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #30*8]
  br x16
.globl _vt_wrap_31
.align 2
_vt_wrap_31:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #31
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #31*8]
  br x16
.globl _vt_wrap_35
.align 2
_vt_wrap_35:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #35
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #35*8]
  br x16
.globl _vt_wrap_36
.align 2
_vt_wrap_36:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #36
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #36*8]
  br x16
.globl _vt_wrap_37
.align 2
_vt_wrap_37:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #37
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #37*8]
  br x16
.globl _vt_wrap_38
.align 2
_vt_wrap_38:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #38
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #38*8]
  br x16
.globl _vt_wrap_42
.align 2
_vt_wrap_42:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #42
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #42*8]
  br x16
.globl _vt_wrap_43
.align 2
_vt_wrap_43:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #43
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #43*8]
  br x16
.globl _vt_wrap_44
.align 2
_vt_wrap_44:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #44
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #44*8]
  br x16
.globl _vt_wrap_45
.align 2
_vt_wrap_45:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #45
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #45*8]
  br x16
.globl _vt_wrap_49
.align 2
_vt_wrap_49:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #49
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #49*8]
  br x16
.globl _vt_wrap_50
.align 2
_vt_wrap_50:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #50
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #50*8]
  br x16
.globl _vt_wrap_51
.align 2
_vt_wrap_51:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #51
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #51*8]
  br x16
.globl _vt_wrap_52
.align 2
_vt_wrap_52:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #52
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #52*8]
  br x16
.globl _vt_wrap_56
.align 2
_vt_wrap_56:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #56
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #56*8]
  br x16
.globl _vt_wrap_57
.align 2
_vt_wrap_57:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #57
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #57*8]
  br x16
.globl _vt_wrap_58
.align 2
_vt_wrap_58:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #58
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #58*8]
  br x16
.globl _vt_wrap_59
.align 2
_vt_wrap_59:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #59
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #59*8]
  br x16
.globl _vt_wrap_63
.align 2
_vt_wrap_63:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #63
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #63*8]
  br x16
.globl _vt_wrap_64
.align 2
_vt_wrap_64:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #64
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #64*8]
  br x16
.globl _vt_wrap_65
.align 2
_vt_wrap_65:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #65
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #65*8]
  br x16
.globl _vt_wrap_66
.align 2
_vt_wrap_66:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #66
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #66*8]
  br x16
.globl _vt_wrap_70
.align 2
_vt_wrap_70:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #70
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #70*8]
  br x16
.globl _vt_wrap_71
.align 2
_vt_wrap_71:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #71
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #71*8]
  br x16
.globl _vt_wrap_72
.align 2
_vt_wrap_72:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #72
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #72*8]
  br x16
.globl _vt_wrap_73
.align 2
_vt_wrap_73:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #73
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #73*8]
  br x16
.globl _vt_wrap_77
.align 2
_vt_wrap_77:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #77
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #77*8]
  br x16
.globl _vt_wrap_78
.align 2
_vt_wrap_78:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #78
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #78*8]
  br x16
.globl _vt_wrap_79
.align 2
_vt_wrap_79:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #79
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #79*8]
  br x16
.globl _vt_wrap_80
.align 2
_vt_wrap_80:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #80
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #80*8]
  br x16
.globl _vt_wrap_81
.align 2
_vt_wrap_81:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #81
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #81*8]
  br x16
.globl _vt_wrap_82
.align 2
_vt_wrap_82:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #82
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #82*8]
  br x16
.globl _vt_wrap_83
.align 2
_vt_wrap_83:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #83
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #83*8]
  br x16
.globl _vt_wrap_84
.align 2
_vt_wrap_84:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #84
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #84*8]
  br x16
.globl _vt_wrap_85
.align 2
_vt_wrap_85:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #85
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #85*8]
  br x16
.globl _vt_wrap_86
.align 2
_vt_wrap_86:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #86
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #86*8]
  br x16
.globl _vt_wrap_87
.align 2
_vt_wrap_87:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #87
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #87*8]
  br x16
.globl _vt_wrap_88
.align 2
_vt_wrap_88:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #88
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #88*8]
  br x16
.globl _vt_wrap_89
.align 2
_vt_wrap_89:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #89
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #89*8]
  br x16
.globl _vt_wrap_90
.align 2
_vt_wrap_90:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #90
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #90*8]
  br x16
.globl _vt_wrap_91
.align 2
_vt_wrap_91:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #91
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #91*8]
  br x16
.globl _vt_wrap_92
.align 2
_vt_wrap_92:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #92
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #92*8]
  br x16
.globl _vt_wrap_93
.align 2
_vt_wrap_93:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #93
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #93*8]
  br x16
.globl _vt_wrap_94
.align 2
_vt_wrap_94:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #94
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #94*8]
  br x16
.globl _vt_wrap_95
.align 2
_vt_wrap_95:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #95
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #95*8]
  br x16
.globl _vt_wrap_96
.align 2
_vt_wrap_96:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #96
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #96*8]
  br x16
.globl _vt_wrap_97
.align 2
_vt_wrap_97:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #97
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #97*8]
  br x16
.globl _vt_wrap_98
.align 2
_vt_wrap_98:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #98
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #98*8]
  br x16
.globl _vt_wrap_99
.align 2
_vt_wrap_99:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #99
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #99*8]
  br x16
.globl _vt_wrap_100
.align 2
_vt_wrap_100:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #100
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #100*8]
  br x16
.globl _vt_wrap_101
.align 2
_vt_wrap_101:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #101
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #101*8]
  br x16
.globl _vt_wrap_102
.align 2
_vt_wrap_102:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #102
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #102*8]
  br x16
.globl _vt_wrap_103
.align 2
_vt_wrap_103:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #103
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #103*8]
  br x16
.globl _vt_wrap_104
.align 2
_vt_wrap_104:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #104
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #104*8]
  br x16
.globl _vt_wrap_105
.align 2
_vt_wrap_105:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #105
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #105*8]
  br x16
.globl _vt_wrap_106
.align 2
_vt_wrap_106:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #106
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #106*8]
  br x16
.globl _vt_wrap_107
.align 2
_vt_wrap_107:
  sub sp, sp, #0x100
  stp x0,x1,[sp,#0x00]
  stp x2,x3,[sp,#0x10]
  stp x4,x5,[sp,#0x20]
  stp x6,x7,[sp,#0x30]
  stp q0,q1,[sp,#0x40]
  stp q2,q3,[sp,#0x50]
  stp q4,q5,[sp,#0x60]
  stp q6,q7,[sp,#0x70]
  stp x8,x30,[sp,#0x80]
  mov x0, #107
  mov x1, sp
  bl _vt_log_wrap
  ldp x8,x30,[sp,#0x80]
  ldp q6,q7,[sp,#0x70]
  ldp q4,q5,[sp,#0x60]
  ldp q2,q3,[sp,#0x50]
  ldp q0,q1,[sp,#0x40]
  ldp x6,x7,[sp,#0x30]
  ldp x4,x5,[sp,#0x20]
  ldp x2,x3,[sp,#0x10]
  ldp x0,x1,[sp,#0x00]
  add sp, sp, #0x100
  adrp x16, _g_orig_fn@PAGE
  add x16, x16, _g_orig_fn@PAGEOFF
  ldr x16, [x16, #107*8]
  br x16
