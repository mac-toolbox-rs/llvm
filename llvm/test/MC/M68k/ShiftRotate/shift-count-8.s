; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -filetype=obj %s -o - \
; RUN:   | llvm-objdump -d - | FileCheck %s --check-prefix=DIS

; A shift or rotate count of 8 is encoded as 0 in its 3-bit field, and must
; be disassembled as 8 again (it was printed as #0).

; CHECK:      lsl.b  #8, %d1
; CHECK-SAME: encoding: [0xe1,0x09]
; DIS:        e1 09   lsl.b #8, %d1
lsl.b	#8, %d1
; CHECK:      lsl.w  #8, %d2
; CHECK-SAME: encoding: [0xe1,0x4a]
; DIS:        e1 4a   lsl.w #8, %d2
lsl.w	#8, %d2
; CHECK:      lsl.l  #8, %d3
; CHECK-SAME: encoding: [0xe1,0x8b]
; DIS:        e1 8b   lsl.l #8, %d3
lsl.l	#8, %d3
; CHECK:      lsr.b  #8, %d1
; CHECK-SAME: encoding: [0xe0,0x09]
; DIS:        e0 09   lsr.b #8, %d1
lsr.b	#8, %d1
; CHECK:      lsr.w  #8, %d2
; CHECK-SAME: encoding: [0xe0,0x4a]
; DIS:        e0 4a   lsr.w #8, %d2
lsr.w	#8, %d2
; CHECK:      lsr.l  #8, %d3
; CHECK-SAME: encoding: [0xe0,0x8b]
; DIS:        e0 8b   lsr.l #8, %d3
lsr.l	#8, %d3
; CHECK:      asr.b  #8, %d1
; CHECK-SAME: encoding: [0xe0,0x01]
; DIS:        e0 01   asr.b #8, %d1
asr.b	#8, %d1
; CHECK:      asr.w  #8, %d2
; CHECK-SAME: encoding: [0xe0,0x42]
; DIS:        e0 42   asr.w #8, %d2
asr.w	#8, %d2
; CHECK:      asr.l  #8, %d3
; CHECK-SAME: encoding: [0xe0,0x83]
; DIS:        e0 83   asr.l #8, %d3
asr.l	#8, %d3
; CHECK:      rol.b  #8, %d1
; CHECK-SAME: encoding: [0xe1,0x19]
; DIS:        e1 19   rol.b #8, %d1
rol.b	#8, %d1
; CHECK:      rol.w  #8, %d2
; CHECK-SAME: encoding: [0xe1,0x5a]
; DIS:        e1 5a   rol.w #8, %d2
rol.w	#8, %d2
; CHECK:      rol.l  #8, %d3
; CHECK-SAME: encoding: [0xe1,0x9b]
; DIS:        e1 9b   rol.l #8, %d3
rol.l	#8, %d3
; CHECK:      ror.b  #8, %d1
; CHECK-SAME: encoding: [0xe0,0x19]
; DIS:        e0 19   ror.b #8, %d1
ror.b	#8, %d1
; CHECK:      ror.w  #8, %d2
; CHECK-SAME: encoding: [0xe0,0x5a]
; DIS:        e0 5a   ror.w #8, %d2
ror.w	#8, %d2
; CHECK:      ror.l  #8, %d3
; CHECK-SAME: encoding: [0xe0,0x9b]
; DIS:        e0 9b   ror.l #8, %d3
ror.l	#8, %d3
