; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s

; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%sr/%d0, -(%sp)
; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%d0/%sr, -(%sp)
; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%d0-%pc, -(%sp)
