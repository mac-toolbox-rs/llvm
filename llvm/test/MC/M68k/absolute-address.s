; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: not llvm-mc -triple=m68k --defsym=ERR=1 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR

; An absolute long address is 32 bits whatever the size of the data, but the
; operand of a byte or word access was checked as an 8-bit or 16-bit value,
; so `move.w 0x8000,%d0` and `move.w %sr,0x12345678` were invalid operands.

; CHECK: move.b $80, %d0 ; encoding: [0x10,0x39,0x00,0x00,0x00,0x80]
move.b 0x80, %d0
; CHECK: move.w $8000, %d0 ; encoding: [0x30,0x39,0x00,0x00,0x80,0x00]
move.w 0x8000, %d0
; CHECK: move.w %sr, $12345678 ; encoding: [0x40,0xf9,0x12,0x34,0x56,0x78]
move.w %sr, 0x12345678
; CHECK: move.b %d0, $ffff8000 ; encoding: [0x13,0xc0,0xff,0xff,0x80,0x00]
move.b %d0, 0xffff8000
; CHECK: move.l $fffffffe, %d0 ; encoding: [0x20,0x39,0xff,0xff,0xff,0xfe]
move.l -2, %d0
; CHECK: jsr $8000 ; encoding: [0x4e,0xb9,0x00,0x00,0x80,0x00]
jsr 0x8000

; A minus is a predecrement only before a parenthesis: -2(%a0) was
; "expected (".
; CHECK: move.w (-2,%a0), %d0 ; encoding: [0x30,0x28,0xff,0xfe]
move.w -2(%a0), %d0
; CHECK: move.w (-x,%a0), %d0 ; encoding: [0x30,0x28,A,A]
move.w -x(%a0), %d0
; CHECK: move.w -(%a0), %d0 ; encoding: [0x30,0x20]
move.w -(%a0), %d0

.ifdef ERR
; ERR: :[[@LINE+1]]:8: error: invalid operand for instruction
move.l 0x100000000, %d0
.endif
