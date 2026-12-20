; RUN: llvm-mc -triple=m68k -show-encoding %s 2>&1 | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68020 -show-encoding %s 2>&1 | FileCheck %s
; RUN: not llvm-mc -triple=m68k -defsym=ERR=1 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR --implicit-check-not=error:

; A branch displacement that is a constant of 0 or -1 cannot use the byte
; form: a byte of $00 says that a word displacement follows, and $FF a long
; one. `bra 0` and `bsr.b 0` gave 6000 and 6100, so the CPU took the next
; word as the displacement, and `bra -1` gave 60FF. bra and Bcc now take the
; word form, as a displacement resolved later already did, and bsr.b is an
; error.

; CHECK:      bra $0 ; encoding: [0x60,0x00,0x00,0x00]
bra	0
; CHECK-NEXT: beq $0 ; encoding: [0x67,0x00,0x00,0x00]
beq	0
; CHECK-NEXT: bsr.w $0 ; encoding: [0x61,0x00,0x00,0x00]
bsr.w	0
; CHECK-NEXT: bra -$1 ; encoding: [0x60,0x00,0xff,0xff]
bra	-1
; CHECK-NEXT: bne -$1 ; encoding: [0x66,0x00,0xff,0xff]
bne	-1
.set	zero, 0
; CHECK:      bra $0 ; encoding: [0x60,0x00,0x00,0x00]
bra	zero
; The byte form takes the others.
; CHECK-NEXT: bra $1 ; encoding: [0x60,0x01]
bra	1
; CHECK-NEXT: bra -$2 ; encoding: [0x60,0xfe]
bra	-2
; CHECK-NEXT: bsr.b -$80 ; encoding: [0x61,0x80]
bsr.b	-128

.ifdef ERR
; ERR: :[[@LINE+1]]:7: error: invalid operand for instruction
bsr.b	0
; ERR: :[[@LINE+1]]:7: error: invalid operand for instruction
bsr.b	-1
.endif
