; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s
; RUN: not llvm-mc -triple=m68k -mcpu=M68010 %s 2>&1 | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68020 -show-encoding %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=M68020

; A PC-relative destination of cmpi is new in the 68020; the 68000 and the
; 68010 used to accept it.

; CHECK: :[[@LINE+2]]:{{[0-9]+}}: error:
; M68020: encoding: [0x0c,0x7a,0x00,0x01,0x00,0x08]
cmpi.w	#1, (8,%pc)
; CHECK: :[[@LINE+2]]:{{[0-9]+}}: error:
; M68020: encoding: [0x0c,0xbb,0x00,0x00,0x00,0x01,0x08,0x08]
cmpi.l	#1, (8,%pc,%d0)
; CHECK-NOT: error
; M68020: encoding: [0x0c,0x50,0x00,0x01]
cmpi.w	#1, (%a0)
