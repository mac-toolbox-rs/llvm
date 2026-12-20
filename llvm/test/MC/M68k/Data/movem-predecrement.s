; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -filetype=obj %s -o - \
; RUN:   | llvm-objdump -d - | FileCheck %s --check-prefix=DIS

; With a predecrement operand, movem's register mask is in the opposite order
; (bit 15 is %d0). The disassembler did not reverse it back, so
; `movem.l %d0-%d3/%a0-%a2, -(%sp)` was printed as
; `movem.l %d5-%d7/%a4-%sp, -(%sp)`. Masks that read the same both ways, such
; as %d0-%d7/%a0-%a6 (0xfffe), hid this.

; CHECK:      movem.l  %d0-%d3/%a0-%a2, -(%sp)
; CHECK-SAME: encoding: [0x48,0xe7,0xf0,0xe0]
; DIS:        48 e7 f0 e0   movem.l %d0-%d3/%a0-%a2, -(%sp)
movem.l	%d0-%d3/%a0-%a2, -(%sp)
; CHECK:      movem.l  %d0, -(%sp)
; CHECK-SAME: encoding: [0x48,0xe7,0x80,0x00]
; DIS-NEXT:   48 e7 80 00   movem.l %d0, -(%sp)
movem.l	%d0, -(%sp)
; CHECK:      movem.l  %sp, -(%a0)
; CHECK-SAME: encoding: [0x48,0xe0,0x00,0x01]
; DIS-NEXT:   48 e0 00 01   movem.l %sp, -(%a0)
movem.l	%sp, -(%a0)
; CHECK:      movem.w  %d2/%d7/%a5, -(%a1)
; CHECK-SAME: encoding: [0x48,0xa1,0x21,0x04]
; DIS-NEXT:   48 a1 21 04   movem.w %d2/%d7/%a5, -(%a1)
movem.w	%d2/%d7/%a5, -(%a1)

; The other modes keep the usual order (bit 0 is %d0).
; CHECK:      movem.l  (%sp)+, %d0-%d3/%a0-%a2
; CHECK-SAME: encoding: [0x4c,0xdf,0x07,0x0f]
; DIS-NEXT:   4c df 07 0f   movem.l (%sp)+, %d0-%d3/%a0-%a2
movem.l	(%sp)+, %d0-%d3/%a0-%a2
; CHECK:      movem.l  %d0-%d3/%a6, (%a0)
; CHECK-SAME: encoding: [0x48,0xd0,0x40,0x0f]
; DIS-NEXT:   48 d0 40 0f   movem.l %d0-%d3/%a6, (%a0)
movem.l	%d0-%d3/%a6, (%a0)
