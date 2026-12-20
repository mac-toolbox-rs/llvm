; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: not llvm-mc -triple=m68k --defsym=ERR=1 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR

; An immediate that did not fit its size was silently cut to its low bits:
; `move.b #0x1234,%d0` wrote 0x34, `ori.b #0x1ff,%ccr` 0xff, and
; `moveq #128,%d0` -128. A constant must now fit, signed or unsigned; the data
; of moveq is sign-extended, so it must fit as a signed byte.

; CHECK: move.b #255, %d0 ; encoding: [0x10,0x3c,0x00,0xff]
move.b #255, %d0
; CHECK: move.b #-128, %d0 ; encoding: [0x10,0x3c,0x00,0x80]
move.b #-128, %d0
; CHECK: move.w #65535, %d0 ; encoding: [0x30,0x3c,0xff,0xff]
move.w #65535, %d0
; CHECK: move.w #-32768, %d0 ; encoding: [0x30,0x3c,0x80,0x00]
move.w #-32768, %d0
; CHECK: move.l #4294967295, %d0 ; encoding: [0x20,0x3c,0xff,0xff,0xff,0xff]
move.l #0xffffffff, %d0
; CHECK: ori.b #-1, %ccr ; encoding: [0x00,0x3c,0x00,0xff]
ori.b #-1, %ccr
; CHECK: andi.w #65535, %sr ; encoding: [0x02,0x7c,0xff,0xff]
andi.w #0xffff, %sr
; CHECK: moveq #127, %d0 ; encoding: [0x70,0x7f]
moveq #127, %d0
; CHECK: moveq #-128, %d0 ; encoding: [0x70,0x80]
moveq #-128, %d0
; A value that is not known yet is checked by its fixup.
; CHECK: move.b #sym, %d0 ; encoding: [0x10,0x3c,0x00,A]
move.b #sym, %d0

.ifdef ERR
; ERR: :[[@LINE+1]]:8: error: invalid operand for instruction
move.b #0x1234, %d0
; ERR: :[[@LINE+1]]:8: error: invalid operand for instruction
move.b #-257, %d0
; ERR: :[[@LINE+1]]:8: error: invalid operand for instruction
move.w #0x12345, %d0
; ERR: :[[@LINE+1]]:8: error: invalid operand for instruction
move.l #0x100000000, %d0
; ERR: :[[@LINE+1]]:7: error: invalid operand for instruction
ori.b #0x1ff, %ccr
; ERR: :[[@LINE+1]]:7: error: invalid operand for instruction
ori.w #0x12345, %sr
; ERR: :[[@LINE+1]]:7: error: invalid operand for instruction
moveq #128, %d0
; ERR: :[[@LINE+1]]:7: error: invalid operand for instruction
moveq #-129, %d0
; ERR: :[[@LINE+1]]:7: error: invalid operand for instruction
add.w #70000, %d0
.endif
