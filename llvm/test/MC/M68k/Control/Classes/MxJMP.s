; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s

; CHECK:      jmp  (%a0)
; CHECK-SAME: encoding: [0x4e,0xd0]
jmp	(%a0)

; The other control modes, as for jsr.
; CHECK:      jmp  (4,%pc)
; CHECK-SAME: encoding: [0x4e,0xfa,0x00,0x04]
jmp	(4,%pc)
; CHECK:      jmp  (2,%pc,%d0)
; CHECK-SAME: encoding: [0x4e,0xfb,0x08,0x02]
jmp	(2,%pc,%d0)
; CHECK:      jmp  (4,%a0)
; CHECK-SAME: encoding: [0x4e,0xe8,0x00,0x04]
jmp	(4,%a0)
; CHECK:      jmp  (-2,%a1,%d0.W)
; CHECK-SAME: encoding: [0x4e,0xf1,0x00,0xfe]
jmp	(-2,%a1,%d0.w)
