; RUN: not llvm-mc -triple=m68k -mcpu=M68020 %s 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:
; RUN: not llvm-mc -triple=m68k -mcpu=M68000 %s 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:

; -(%pc) and (%pc)+ are not addressing modes. On the 68020 the full-format
; operand check read their displacement, which they do not have, and crashed.

; CHECK: :[[@LINE+1]]:5: error: invalid operand for instruction
lea	-(%pc), %a0
; CHECK: :[[@LINE+1]]:5: error: invalid operand for instruction
jsr	(%pc)+
; CHECK: :[[@LINE+1]]:5: error: invalid operand for instruction
jmp	-(%pc)
; CHECK: :[[@LINE+1]]:8: error: invalid operand for instruction
move.l	(%pc)+, %d0
