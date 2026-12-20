; RUN: llvm-mc -triple=m68k -filetype=obj %s -o - \
; RUN:   | llvm-objdump -d - | FileCheck %s

; Negative displacements and moveq data disassemble to what was assembled.

; CHECK: 30 28 ff fe   move.w (-2,%a0), %d0
move.w	(-2,%a0), %d0
; CHECK: 30 30 08 fe   move.w (-2,%a0,%d0), %d0
move.w	(-2,%a0,%d0), %d0
; CHECK: 41 fa ff fc   lea (-4,%pc), %a0
lea	(-4,%pc), %a0
; CHECK: 41 fb 08 80   lea (-128,%pc,%d0), %a0
lea	(-128,%pc,%d0), %a0
; CHECK: 70 ff         moveq #-1, %d0
moveq	#-1, %d0
