; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s
; RUN: not llvm-mc -triple=m68k -mcpu=M68000 %s 2>&1 | FileCheck %s

; A data or address register operand must not take SR, CCR, PC or an FP
; register. They have no register number, so these were encoded as if they
; named %d0: `move.w %ccr, %d1` on the 68000, which has no move from CCR,
; became `move.w %d0, %d1` (0x3200). An operand of PC crashed the parser.

; Move from CCR is a 68010 instruction.
; CHECK: :[[@LINE+1]]:1: error: instruction requires a CPU feature not currently enabled
move.w	%ccr, %d1
; CHECK: :[[@LINE+1]]:1: error: instruction requires a CPU feature not currently enabled
move.w	%ccr, (%a0)

; CHECK: :[[@LINE+1]]:14: error: invalid operand for instruction
move.w	%ccr, %a1
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
add.w	%sr, %d0
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
and.w	%ccr, %d0
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
cmp.w	%sr, %d0
; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
adda.l	%sr, %a0

; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.l	%pc, %d0
; CHECK: :[[@LINE+1]]:13: error: invalid operand for instruction
move.l	%d0, %pc
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
add.l	%pc, %d0
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
sub.l	%pc, %a0

; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.l	%fp0, %d0
; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.l	%fpcr, %d0
; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.l	%fpiar, %a0
; CHECK: :[[@LINE+1]]:6: error: invalid operand for instruction
or.l	%fpsr, %d0
