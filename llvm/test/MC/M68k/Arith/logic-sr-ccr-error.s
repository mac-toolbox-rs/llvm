; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s

; CCR takes a byte operation and SR a word one.

; CHECK: :[[@LINE+1]]:11: error: invalid operand for instruction
ori.w	#1, %ccr
; CHECK: :[[@LINE+1]]:12: error: invalid operand for instruction
andi.b	#1, %sr
; CHECK: :[[@LINE+1]]:12: error: invalid operand for instruction
eori.l	#1, %sr
