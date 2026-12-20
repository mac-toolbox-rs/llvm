; RUN: not llvm-mc -triple=m68k -mcpu=M68040 %s 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:

; A name that starts with "fp" but is not a floating-point register, such as
; %fpx or %fp8, hit the assertion "Unrecognized FP control register name".
; It is not a register.

; CHECK: :[[@LINE+1]]:{{[0-9]+}}: error: unexpected token parsing operands
move.l	%fpx, %d0
; CHECK: :[[@LINE+1]]:{{[0-9]+}}: error: unexpected token parsing operands
fmove.l	%fp8, %d0
; CHECK: :[[@LINE+1]]:{{[0-9]+}}: error: expected register
move.l	%d0, (%a0,%fpz)
; CHECK: :[[@LINE+1]]:{{[0-9]+}}: error: expected end register
movem.l	%d0-%fpq, -(%sp)
; CHECK: :[[@LINE+1]]:{{[0-9]+}}: error: expected register
lea	(2,%pc,%fpx.w), %a0
