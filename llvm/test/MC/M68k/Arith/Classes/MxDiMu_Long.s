; RUN: llvm-mc -triple=m68k -mcpu=M68020 -show-encoding %s | FileCheck %s
; RUN: not llvm-mc -triple=m68k -mcpu=M68000 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR --implicit-check-not=encoding
; RUN: not llvm-mc -triple=m68k -mcpu=M68010 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR --implicit-check-not=encoding

; The 32-bit multiply and divide are new in the 68020; the 68000 and the
; 68010 used to accept them.

; CHECK:	divs.l	%d1, %d0
; CHECK-SAME:	encoding: [0x4c,0x41,0x08,0x00]
; ERR: :[[@LINE+1]]:{{[0-9]+}}: error:
divs.l	%d1, %d0
; CHECK:	divu.l	%d1, %d0
; CHECK-SAME:	encoding: [0x4c,0x41,0x00,0x00]
; ERR: :[[@LINE+1]]:{{[0-9]+}}: error:
divu.l	%d1, %d0
; The remainder register (Dr) must be the quotient register (Dq). Otherwise
; the instruction is divsl.l or divul.l, which writes the remainder to Dr.
; CHECK:	divs.l	%d0, %d4
; CHECK-SAME:	encoding: [0x4c,0x40,0x48,0x04]
; ERR: :[[@LINE+1]]:{{[0-9]+}}: error:
divs.l	%d0, %d4
; CHECK:	divu.l	%d2, %d1
; CHECK-SAME:	encoding: [0x4c,0x42,0x10,0x01]
; ERR: :[[@LINE+1]]:{{[0-9]+}}: error:
divu.l	%d2, %d1
; CHECK:      muls.l  %d1, %d0
; CHECK-SAME: encoding: [0x4c,0x01,0x08,0x00]
; ERR: :[[@LINE+1]]:{{[0-9]+}}: error:
muls.l	%d1, %d0
; CHECK:      mulu.l  %d1, %d0
; CHECK-SAME: encoding: [0x4c,0x01,0x00,0x00]
; ERR: :[[@LINE+1]]:{{[0-9]+}}: error:
mulu.l	%d1, %d0
