; RUN: llvm-mc -triple=m68k -show-encoding --defsym=OK=1 %s | FileCheck %s
; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s --check-prefix=ERR
; RUN: not llvm-mc -triple=m68k -filetype=obj --defsym=FIXUP=1 %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --check-prefix=FIXUP

; A displacement that does not fit its field silently kept its low bits:
; (32768,%a0) was (-32768,%a0), and (128,%a0,%d1) was (-128,%a0,%d1).

.ifdef OK
; CHECK: lea (32767,%a0), %a1 ; encoding: [0x43,0xe8,0x7f,0xff]
lea (32767,%a0), %a1
; CHECK: lea (-32768,%a0), %a1 ; encoding: [0x43,0xe8,0x80,0x00]
lea (-32768,%a0), %a1
; CHECK: lea (127,%a0,%d1), %a1 ; encoding: [0x43,0xf0,0x18,0x7f]
lea (127,%a0,%d1), %a1
; CHECK: lea (-128,%a0,%d1), %a1 ; encoding: [0x43,0xf0,0x18,0x80]
lea (-128,%a0,%d1), %a1
; CHECK: lea (32767,%pc), %a1 ; encoding: [0x43,0xfa,0x7f,0xff]
lea (32767,%pc), %a1
; CHECK: lea (-128,%pc,%d1), %a1 ; encoding: [0x43,0xfb,0x18,0x80]
lea (-128,%pc,%d1), %a1
.elseif FIXUP
; A PC-relative displacement to a label is checked when it is known.
; FIXUP: :[[@LINE+1]]:6: error: fixup value out of range
lea (far,%pc), %a0
; FIXUP: :[[@LINE+1]]:9: error: fixup value out of range
move.w (far,%pc,%d0), %d1
; FIXUP-NOT: error
lea (near,%pc), %a0
near:
.fill 40000, 1, 0
far:
.else
; ERR: :[[@LINE+1]]:5: error: invalid operand for instruction
lea (32768,%a0), %a1
; ERR: :[[@LINE+1]]:5: error: invalid operand for instruction
lea (-32769,%a0), %a1
; ERR: :[[@LINE+1]]:5: error: invalid operand for instruction
lea (128,%a0,%d1), %a1
; ERR: :[[@LINE+1]]:5: error: invalid operand for instruction
lea (-129,%a0,%d1), %a1
; ERR: :[[@LINE+1]]:8: error: invalid operand for instruction
move.w (32768,%a0), %d0
; ERR: :[[@LINE+1]]:13: error: invalid operand for instruction
move.w %d0, (128,%a0,%d1)
; ERR: :[[@LINE+1]]:5: error: invalid operand for instruction
lea (32768,%pc), %a1
; ERR: :[[@LINE+1]]:5: error: invalid operand for instruction
lea (65540,%pc,%d0.w), %a0
.endif
; ERR-NOT: error
