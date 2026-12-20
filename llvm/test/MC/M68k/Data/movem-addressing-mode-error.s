; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s

; movem stores registers to memory with any alterable control mode or -(An),
; and loads them with any control mode or (An)+. A store to (An)+ and a load
; from -(An) are illegal instructions, which the assembler wrote (48DF 0003
; and 4CE7 C000).

; CHECK: :[[@LINE+1]]:18: error: invalid operand for instruction
movem.l %d0-%d1, (%sp)+
; CHECK: :[[@LINE+1]]:14: error: invalid operand for instruction
movem.w %d0, (%a0)+
; CHECK: :[[@LINE+1]]:9: error: invalid operand for instruction
movem.l -(%sp), %d0-%d1
; CHECK: :[[@LINE+1]]:9: error: invalid operand for instruction
movem.w -(%a0), %d0
; CHECK-NOT: error
