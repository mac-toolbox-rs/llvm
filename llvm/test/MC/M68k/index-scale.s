; RUN: not llvm-mc -triple=m68k -mcpu=M68000 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefixes=ERR,ERR00
; RUN: not llvm-mc -triple=m68k -mcpu=M68020 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefixes=ERR,ERR20
; RUN: llvm-mc -triple=m68k -mcpu=M68000 -show-encoding --defsym=SCALE1=1 %s \
; RUN:   | FileCheck %s --check-prefix=ENC

; The scale factor of an index register was dropped from (d8,An,Xn*s): the
; brief extension word was written with a scale of 1, so the address was
; wrong. The 68000 and 68010 have no scale field, and (d8,An,Xn) has no scale
; operand on the 68020 either.

.ifdef SCALE1
; A scale of 1 is the plain index.
; ENC: lea (2,%a0,%d1), %a1 ; encoding: [0x43,0xf0,0x18,0x02]
lea (2,%a0,%d1*1), %a1
; ENC: lea (2,%a0,%d1.W), %a1 ; encoding: [0x43,0xf0,0x10,0x02]
lea (2,%a0,%d1.w*1), %a1
.else
; ERR00: :[[@LINE+2]]:16: error: scale factor requires the 68020 or later
; ERR20: :[[@LINE+1]]:16: error: scale factor is only supported with the program counter as the base
lea (2,%a0,%d1*2), %a1
; ERR00: :[[@LINE+2]]:22: error: scale factor requires the 68020 or later
; ERR20: :[[@LINE+1]]:22: error: scale factor is only supported with the program counter as the base
move.l (-4,%a2,%d0.l*4), %d1
; ERR00: :[[@LINE+2]]:26: error: scale factor requires the 68020 or later
; ERR20: :[[@LINE+1]]:26: error: scale factor is only supported with the program counter as the base
move.w %d0, (2,%a0,%d1.w*8)
; ERR00: :[[@LINE+1]]:16: error: scale factor requires the 68020 or later
lea (2,%pc,%d1*4), %a1
.endif
; ERR-NOT: error
