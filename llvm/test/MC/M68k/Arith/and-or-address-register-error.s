; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s
; RUN: not llvm-mc -triple=m68k -mcpu=M68040 %s 2>&1 | FileCheck %s

; AND and OR take no address register as the source: mode 001 is an illegal
; opcode for them, unlike for ADD and SUB.

; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
and.l	%a0, %d7
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
and.w	%a1, %d3
; CHECK: :[[@LINE+1]]:6: error: invalid operand for instruction
or.l	%a0, %d0
; CHECK: :[[@LINE+1]]:6: error: invalid operand for instruction
or.w	%a0, %d2
; CHECK-NOT: error
add.l	%a0, %d0
sub.w	%a1, %d1
and.l	%d0, %d1
or.w	%d2, %d5
