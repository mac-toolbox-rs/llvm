; RUN: llvm-mc -triple=m68k -mcpu=M68010 -show-encoding %s | FileCheck %s
; RUN: not llvm-mc -triple=m68k -mcpu=M68000 -show-encoding %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=M68000

; bkpt is new in the 68010; the 68000 used to accept it.

; CHECK:      trap #13
; CHECK-SAME: encoding: [0x4e,0x4d]
trap	#13
; CHECK:      bkpt #7
; CHECK-SAME: encoding: [0x48,0x4f]
; M68000: :[[@LINE+1]]:{{[0-9]+}}: error:
bkpt	#7
; CHECK:      trapv
; CHECK-SAME: encoding: [0x4e,0x76]
trapv
; CHECK:      illegal
; CHECK-SAME: encoding: [0x4a,0xfc]
illegal
