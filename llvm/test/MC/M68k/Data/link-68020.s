; RUN: not llvm-mc -triple=m68k -mcpu=M68000 %s 2>&1 | FileCheck %s
; RUN: not llvm-mc -triple=m68k -mcpu=M68010 %s 2>&1 | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68020 -show-encoding %s \
; RUN:   | FileCheck %s --check-prefix=M68020

; link.l is new in the 68020. The 68000 and 68010 accepted it, and their
; opcode 480E means nothing there.

; CHECK: :[[@LINE+2]]:{{[0-9]+}}: error:
; M68020: encoding: [0x48,0x0e,0xff,0xff,0xff,0xf8]
link.l	%a6, #-8
; CHECK-NOT: error:
; M68020: encoding: [0x4e,0x56,0xff,0xf8]
link.w	%a6, #-8
