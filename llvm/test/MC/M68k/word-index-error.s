; RUN: not llvm-mc -triple=m68k -mcpu=M68020 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefixes=CHECK,M68020
; RUN: not llvm-mc -triple=m68k -mcpu=M68000 %s 2>&1 | FileCheck %s

; Only a data or address register has a low word to use as a word index.
; `.w` on SR, CCR, PC or an FP register gave no register at all, which the
; 68020's full format read as no index: (sym,%pc,%sr.w) was silently encoded
; as (sym,%pc), an index-suppressed operand.

; CHECK: :[[@LINE+1]]:14: error: only a data or address register can be a word index
lea	(sym,%pc,%sr.w), %a1
; CHECK: :[[@LINE+1]]:14: error: only a data or address register can be a word index
lea	(sym,%pc,%ccr.w), %a1
; CHECK: :[[@LINE+1]]:14: error: only a data or address register can be a word index
lea	(sym,%pc,%pc.w), %a1
; CHECK: :[[@LINE+1]]:14: error: only a data or address register can be a word index
lea	(sym,%pc,%fp0.w), %a1
; CHECK: :[[@LINE+1]]:14: error: only a data or address register can be a word index
lea	(sym,%pc,%sr.w*4), %a1
; CHECK: :[[@LINE+1]]:14: error: only a data or address register can be a word index
jmp	(sym,%pc,%ccr.w)
; CHECK: :[[@LINE+1]]:17: error: only a data or address register can be a word index
jsr	(100000,%pc,%sr.w)
; CHECK: :[[@LINE+1]]:15: error: only a data or address register can be a word index
move.w	(4,%a0,%fpcr.w), %d0

; Without a size, such a register is not an index of the full format either
; (68020 only: the 68000 has no full format).

; M68020: :[[@LINE+1]]:5: error: invalid operand for instruction
lea	(sym,%pc,%sr), %a1
; M68020: :[[@LINE+1]]:5: error: invalid operand for instruction
lea	(sym,%pc,%ccr*4), %a1
; M68020: :[[@LINE+1]]:5: error: invalid operand for instruction
lea	(100000,%pc,%fp0.l), %a1
; M68020: :[[@LINE+1]]:5: error: invalid operand for instruction
jsr	(sym,%pc,%pc)
; M68020: :[[@LINE+1]]:5: error: invalid operand for instruction
jmp	(sym,%pc,%fpiar*2)
