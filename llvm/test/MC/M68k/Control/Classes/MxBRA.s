; RUN: llvm-mc -triple=m68k -filetype=obj %s -o %t
; RUN: llvm-objdump -d %t | FileCheck %s

; A number is the address of the target, so a displacement is written
; relative to the location counter. The displacement is relative to the
; word after the opcode word: .+3 is a displacement of 1.

; CHECK: 60 01 bra .+3
bra	.+3
; CHECK-NEXT: 60 2a bra .+44
bra	.+44
; CHECK-NEXT: 60 00 03 fc bra .+1022
bra	.+1022
