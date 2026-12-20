; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s

; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%sr/%d0, -(%sp)
; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%d0/%sr, -(%sp)
; CHECK: :[[@LINE+1]]:16: error: special registers cannot be used in register masks
movem.l	%d0-%pc, -(%sp)

; A backward range is a range like any other: %d3-%d0 is %d0-%d3, which
; overlaps %d2. It was read as %d3 up to the last register.
; CHECK: :[[@LINE+1]]:20: error: conflicting masked registers
movem.l	%d3-%d0/%d2, (%a0)
