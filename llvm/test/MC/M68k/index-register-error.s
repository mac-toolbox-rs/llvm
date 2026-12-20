; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s

; The index register of (d8,An,Xn) and (d8,PC,Xn) must be a data or address
; register. SR, CCR, PC and the FP registers were accepted and encoded as
; index register %d0.

; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.w	(4,%a0,%sr), %d0
; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.w	(4,%a0,%ccr), %d0
; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.w	(4,%a0,%pc), %d0
; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.w	(4,%a0,%fp1), %d0
; CHECK: :[[@LINE+1]]:13: error: invalid operand for instruction
move.w	%d0, (4,%a0,%fpcr)
; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.w	(4,%pc,%sr), %d0
; CHECK: :[[@LINE+1]]:5: error: invalid operand for instruction
lea	(4,%pc,%ccr), %a0
; CHECK: :[[@LINE+1]]:5: error: invalid operand for instruction
lea	(4,%pc,%fpiar), %a0
