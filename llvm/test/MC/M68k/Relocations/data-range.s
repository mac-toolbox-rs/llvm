; RUN: not llvm-mc -triple=m68k -filetype=obj %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:
; RUN: llvm-mc -triple=m68k -filetype=obj --defsym=INRANGE=1 %s -o - \
; RUN:   | llvm-readelf -x .text - | FileCheck %s --check-prefix=OK

; A value resolved at the end of assembly must fit its field as a signed or
; an unsigned number, as a literal must. The check allowed one bit more, so
; .byte x with x = -200 was silently 0x38, and .short y with y = -40000 was
; 0x63c0.

.ifdef INRANGE
; OK: 0x00000000 80ff8000 ffff8000 0000ffff ffff103c
; OK-NEXT: 0x00000010 0080303c 8000{{ }}
.byte b1, b2
.short w1, w2
.long l1, l2
move.b #b1, %d0
move.w #w1, %d0
b1 = -128
b2 = 255
w1 = -32768
w2 = 65535
l1 = -0x80000000
l2 = 0xffffffff
.else
; CHECK: :[[@LINE+1]]:7: error: fixup value out of range
.byte x
; CHECK: :[[@LINE+1]]:8: error: fixup value out of range
.short y
; CHECK: :[[@LINE+1]]:7: error: fixup value out of range
.long z
; CHECK: :[[@LINE+1]]:9: error: fixup value out of range
move.b #x, %d0
; CHECK: :[[@LINE+1]]:9: error: fixup value out of range
move.w #y, %d0
; CHECK: :[[@LINE+1]]:7: error: fixup value out of range
.byte u
x = -200
y = -40000
z = -0x90000000
u = 256
.endif
