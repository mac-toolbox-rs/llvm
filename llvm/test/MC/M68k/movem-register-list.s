; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s

; A register range that runs backwards named the registers outside it:
; `%d3-%d0` became %d3-%d7/%a0-%sp. As in GNU as, it is the same range as
; one that runs forwards.

; CHECK: movem.l %d0-%d3, -(%sp) ; encoding: [0x48,0xe7,0xf0,0x00]
movem.l	%d3-%d0, -(%sp)
; CHECK: movem.l %d0/%a1-%a2, (%a0) ; encoding: [0x48,0xd0,0x06,0x01]
movem.l	%d0/%a2-%a1, (%a0)
; CHECK: movem.l (%a0)+, %d0-%d7/%a0 ; encoding: [0x4c,0xd8,0x01,0xff]
movem.l	(%a0)+, %a0-%d0
