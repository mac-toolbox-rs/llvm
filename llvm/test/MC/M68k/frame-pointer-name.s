; RUN: llvm-mc -triple=m68k -mcpu=M68040 -show-encoding %s | FileCheck %s

; %fp is %a6, as in GNU as.

; CHECK: link.w %a6, #-8 ; encoding: [0x4e,0x56,0xff,0xf8]
link.w %fp, #-8
; CHECK: move.l (8,%a6), %d0 ; encoding: [0x20,0x2e,0x00,0x08]
move.l (8,%fp), %d0
; CHECK: movem.l %d0/%a6, -(%sp) ; encoding: [0x48,0xe7,0x80,0x02]
movem.l %d0/%fp, -(%sp)
; CHECK: unlk %a6 ; encoding: [0x4e,0x5e]
unlk %FP
; The floating-point data registers are unchanged.
; CHECK: fmove.x %fp0, %fp1 ; encoding: [0xf2,0x00,0x00,0x80]
fmove.x %fp0, %fp1
