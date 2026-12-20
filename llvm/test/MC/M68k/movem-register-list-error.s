; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s

; A register range that runs backwards named the registers outside it:
; `%d3-%d0` became %d3-%d7/%a0-%sp.

; CHECK: :[[@LINE+1]]:16: error: register range must be in ascending order
movem.l	%d3-%d0, -(%sp)
; CHECK: :[[@LINE+1]]:20: error: register range must be in ascending order
movem.l	%d0/%a2-%a1, (%a0)
; CHECK: :[[@LINE+1]]:24: error: register range must be in ascending order
movem.l	(%a0)+, %a0-%d3

; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%sr/%d0, -(%sp)
; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%d0/%sr, -(%sp)
; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%d0-%pc, -(%sp)
