; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s

; The count of a shift or rotate by an immediate is 1 to 8. Others were
; silently truncated to 3 bits: #9 gave a shift by 1, and #0 one by 8.

; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
lsr.w	#0, %d0
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
lsl.l	#9, %d1
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
asr.b	#-1, %d2
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
rol.w	#16, %d3
; CHECK: :[[@LINE+1]]:7: error: invalid operand for instruction
ror.l	#sym, %d4
