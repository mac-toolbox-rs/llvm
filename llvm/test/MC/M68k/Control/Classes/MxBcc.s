; RUN: llvm-mc -triple=m68k -filetype=obj %s -o %t
; RUN: llvm-objdump -d %t | FileCheck %s

; A number is the address of the target, so a displacement is written
; relative to the location counter. The displacement is relative to the
; word after the opcode word: .+3 is a displacement of 1.

; CHECK: 62 01 bhi .+3
bhi	.+3
; CHECK-NEXT: 63 2a bls .+44
bls	.+44
; CHECK-NEXT: 64 01 bcc .+3
bcc	.+3
; CHECK-NEXT: 65 01 bcs .+3
bcs	.+3
; CHECK-NEXT: 66 01 bne .+3
bne	.+3
; CHECK-NEXT: 67 01 beq .+3
beq	.+3
; CHECK-NEXT: 68 01 bvc .+3
bvc	.+3
; CHECK-NEXT: 69 01 bvs .+3
bvs	.+3
; CHECK-NEXT: 6a 01 bpl .+3
bpl	.+3
; CHECK-NEXT: 6b 01 bmi .+3
bmi	.+3
; CHECK-NEXT: 6c 01 bge .+3
bge	.+3
; CHECK-NEXT: 6d 01 blt .+3
blt	.+3
; CHECK-NEXT: 6e 01 bgt .+3
bgt	.+3
; CHECK-NEXT: 6f 01 ble .+3
ble	.+3

; CHECK-NEXT: 62 00 03 fc bhi .+1022
bhi	.+1022
; CHECK-NEXT: 63 00 03 fc bls .+1022
bls	.+1022
; CHECK-NEXT: 64 00 03 fc bcc .+1022
bcc	.+1022
; CHECK-NEXT: 65 00 03 fc bcs .+1022
bcs	.+1022
; CHECK-NEXT: 66 00 03 fc bne .+1022
bne	.+1022
; CHECK-NEXT: 67 00 03 fc beq .+1022
beq	.+1022
; CHECK-NEXT: 68 00 03 fc bvc .+1022
bvc	.+1022
; CHECK-NEXT: 69 00 03 fc bvs .+1022
bvs	.+1022
; CHECK-NEXT: 6a 00 03 fc bpl .+1022
bpl	.+1022
; CHECK-NEXT: 6b 00 03 fc bmi .+1022
bmi	.+1022
; CHECK-NEXT: 6c 00 03 fc bge .+1022
bge	.+1022
; CHECK-NEXT: 6d 00 03 fc blt .+1022
blt	.+1022
; CHECK-NEXT: 6e 00 03 fc bgt .+1022
bgt	.+1022
; CHECK-NEXT: 6f 00 03 fc ble .+1022
ble	.+1022
