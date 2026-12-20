; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -filetype=obj %s -o - \
; RUN:   | llvm-objdump -d - | FileCheck %s --check-prefix=DIS

; The W/L bit of a brief extension word follows the index register: %dN.w
; (the register's low word) clears it. It was always set, so `%d1.w` was
; silently encoded as a long index, and the disassembler could not decode a
; word index at all. An index with no size, or .l, is a long one.

; CHECK:      move.w  (4,%a0,%d1.W), %d0
; CHECK-SAME: encoding: [0x30,0x30,0x10,0x04]
; DIS:        30 30 10 04   move.w (4,%a0,%d1.W), %d0
move.w	(4,%a0,%d1.w), %d0
; CHECK:      move.w  (4,%a0,%d1), %d0
; CHECK-SAME: encoding: [0x30,0x30,0x18,0x04]
; DIS-NEXT:   30 30 18 04   move.w (4,%a0,%d1), %d0
move.w	(4,%a0,%d1.l), %d0
; CHECK:      move.w  (4,%a0,%d1), %d0
; CHECK-SAME: encoding: [0x30,0x30,0x18,0x04]
; DIS-NEXT:   30 30 18 04   move.w (4,%a0,%d1), %d0
move.w	(4,%a0,%d1), %d0
; CHECK:      move.l  %d0, (0,%sp,%sp.W)
; CHECK-SAME: encoding: [0x2f,0x80,0xf0,0x00]
; DIS-NEXT:   2f 80 f0 00   move.l %d0, (0,%sp,%sp.W)
move.l	%d0, (0,%sp,%sp.w)
; CHECK:      move.w  (6,%a3,%a5.W), %d7
; CHECK-SAME: encoding: [0x3e,0x33,0xd0,0x06]
; DIS-NEXT:   3e 33 d0 06   move.w (6,%a3,%a5.W), %d7
move.w	(6,%a3,%a5.w), %d7

; CHECK:      lea  (2,%pc,%d0.W), %a0
; CHECK-SAME: encoding: [0x41,0xfb,0x00,0x02]
; DIS-NEXT:   41 fb 00 02   lea (2,%pc,%d0.W), %a0
lea	(2,%pc,%d0.w), %a0
; CHECK:      lea  (2,%pc,%a1), %a0
; CHECK-SAME: encoding: [0x41,0xfb,0x98,0x02]
; DIS-NEXT:   41 fb 98 02   lea (2,%pc,%a1), %a0
lea	(2,%pc,%a1.l), %a0
