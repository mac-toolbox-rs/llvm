; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s

; An index operand without a displacement read an uninitialized displacement
; and crashed. A missing displacement is 0.

; CHECK: lea (0,%a0,%d1), %a1 ; encoding: [0x43,0xf0,0x18,0x00]
lea (%a0,%d1), %a1
; CHECK: move.l (0,%a2,%a3.W), %d0 ; encoding: [0x20,0x32,0xb0,0x00]
move.l (%a2,%a3.w), %d0
; CHECK: lea (0,%pc,%d1), %a1 ; encoding: [0x43,0xfb,0x18,0x00]
lea (%pc,%d1), %a1

; The program counter has no mode without a displacement: (%pc) is (0,%pc).
; CHECK: lea (0,%pc), %a0 ; encoding: [0x41,0xfa,0x00,0x00]
lea (%pc), %a0
; CHECK: move.w (0,%pc), %d0 ; encoding: [0x30,0x3a,0x00,0x00]
move.w (%pc), %d0

; (%a0) stays address register indirect.
; CHECK: move.w (%a0), %d0 ; encoding: [0x30,0x10]
move.w (%a0), %d0
