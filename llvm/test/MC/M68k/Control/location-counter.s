; RUN: llvm-mc -triple=m68k -filetype=obj %s -o %t
; RUN: llvm-objdump -d -r --no-print-imm-hex %t | FileCheck %s

; An operand can start with the location counter, as GNU as allows. It gave
; "unexpected token parsing operands". A branch displacement is relative to
; the word after the opcode word, so `bra .+4` skips one word.

; CHECK:      0: 60 02 bra
bra	.+4
; CHECK-NEXT: 2: 60 fc bra
bra	.-2
; CHECK-NEXT: 4: 66 fe bne
bne	.
; CHECK-NEXT: 6: 61 80 bsr.b
bsr.b	.-126
; CHECK-NEXT: 8: 51 c8 ff fc dbf %d0
dbf	%d0, .-2
; CHECK-NEXT: c: 4e fa 00 04 jmp (4,%pc)
jmp	(.+6,%pc)
; CHECK-NEXT: 10: 41 f9 00 00 00 00 lea
; CHECK-NEXT: R_68K_32 .text+0x10
lea	., %a0
