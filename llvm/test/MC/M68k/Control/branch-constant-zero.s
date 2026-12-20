; RUN: llvm-mc -triple=m68k -filetype=obj %s -o %t
; RUN: llvm-objdump -d %t | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68020 -filetype=obj %s -o %t.020
; RUN: llvm-objdump -d --mcpu=M68020 %t.020 | FileCheck %s

; A branch displacement of 0 or -1 cannot use the byte form: a byte of $00
; says that a word displacement follows, and $FF a long one. `bra 0` and
; `bsr.b 0` gave 6000 and 6100, so the CPU took the next word as the
; displacement, and `bra -1` gave 60FF. These now take the word form. (A
; number is the address of the target; the displacement is relative to the
; word after the opcode word, so a displacement of 0 is `.+2`.)

; CHECK:      0: 60 00 00 00 bra .+2
bra	.+2
; CHECK-NEXT: 4: 67 00 00 00 beq .+2
beq	.+2
; CHECK-NEXT: 8: 61 00 00 00 bsr.w .+2
bsr.w	.+2
; CHECK-NEXT: c: 61 00 00 00 bsr.w .+2
bsr.b	.+2
; CHECK-NEXT: 10: 60 00 ff ff bra .+1
bra	.+1
; CHECK-NEXT: 14: 66 00 ff ff bne .+1
bne	.+1
; CHECK-NEXT: 18: 61 00 ff ff bsr.w .+1
bsr.b	.+1
; The byte form takes the others.
; CHECK-NEXT: 1c: 60 01 bra .+3
bra	.+3
; CHECK-NEXT: 1e: 60 fe bra .+0
bra	.
; CHECK-NEXT: 20: 61 80 bsr.b .-126
bsr.b	.-126
