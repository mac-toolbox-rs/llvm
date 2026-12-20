; RUN: llvm-mc -triple=m68k -mcpu=M68020 -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68040 -show-encoding %s | FileCheck %s

; On the 68020 and later, (d16,PC) and (d8,PC,Xn) were taken only by lea and
; jsr, in the full format: move, sub, or and the others rejected them, and
; `jsr (4,%pc)` grew to 8 bytes. The full format is now for what the brief
; modes cannot hold: a scale, or a constant displacement that does not fit
; them. A displacement to a label still gets the full format where there is
; one (lea and jsr), and the brief modes elsewhere.

; CHECK: move.w (4,%pc), %sr ; encoding: [0x46,0xfa,0x00,0x04]
move.w (4,%pc), %sr
; CHECK: move.b (-6,%pc), %d0 ; encoding: [0x10,0x3a,0xff,0xfa]
move.b (-6,%pc), %d0
; CHECK: move.l (2,%pc,%d1), %d0 ; encoding: [0x20,0x3b,0x18,0x02]
move.l (2,%pc,%d1), %d0
; CHECK: move.w (sym,%pc), %d0 ; encoding: [0x30,0x3a,A,A]
move.w (sym,%pc), %d0
; CHECK: sub.l (8,%pc), %d1 ; encoding: [0x92,0xba,0x00,0x08]
sub.l (8,%pc), %d1

; CHECK: jsr (4,%pc) ; encoding: [0x4e,0xba,0x00,0x04]
jsr (4,%pc)
; CHECK: lea (4,%pc), %a0 ; encoding: [0x41,0xfa,0x00,0x04]
lea (4,%pc), %a0
; CHECK: lea (-128,%pc,%d0), %a0 ; encoding: [0x41,0xfb,0x08,0x80]
lea (-128,%pc,%d0), %a0

; The full format.
; CHECK: lea (32768,%pc), %a0 ; encoding: [0x41,0xfb,0x09,0x70,0x00,0x00,0x80,0x00]
lea (32768,%pc), %a0
; CHECK: lea (128,%pc,%d0.L), %a0 ; encoding: [0x41,0xfb,0x09,0x30,0x00,0x00,0x00,0x80]
lea (128,%pc,%d0), %a0
; CHECK: lea (2,%pc,%d0.L*4), %a0 ; encoding: [0x41,0xfb,0x0d,0x30,0x00,0x00,0x00,0x02]
lea (2,%pc,%d0*4), %a0
; CHECK: lea (sym,%pc), %a0 ; encoding: [0x41,0xfb,0x09,0x70,A,A,A,A]
lea (sym,%pc), %a0
; CHECK: jsr (sym,%pc) ; encoding: [0x4e,0xbb,0x09,0x70,A,A,A,A]
jsr (sym,%pc)
; CHECK: lea (sym,%pc,%d0.L), %a0 ; encoding: [0x41,0xfb,0x09,0x30,A,A,A,A]
lea (sym,%pc,%d0), %a0
