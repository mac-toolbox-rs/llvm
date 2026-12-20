; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68000 -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68040 -show-encoding %s | FileCheck %s

; ORI, ANDI and EORI to CCR (a byte) and to SR (a word), on every CPU. The
; size may be left off, and the i too, as GNU as allows.

; CHECK:      ori.b  #1, %ccr
; CHECK-SAME: encoding: [0x00,0x3c,0x00,0x01]
ori.b	#1, %ccr
; CHECK:      ori.b  #16, %ccr
; CHECK-SAME: encoding: [0x00,0x3c,0x00,0x10]
ori	#16, %ccr
; CHECK:      ori.b  #2, %ccr
; CHECK-SAME: encoding: [0x00,0x3c,0x00,0x02]
or.b	#2, %ccr
; CHECK:      ori.b  #4, %ccr
; CHECK-SAME: encoding: [0x00,0x3c,0x00,0x04]
or	#4, %ccr
; CHECK:      ori.w  #1792, %sr
; CHECK-SAME: encoding: [0x00,0x7c,0x07,0x00]
ori.w	#0x700, %sr
; CHECK:      ori.w  #8192, %sr
; CHECK-SAME: encoding: [0x00,0x7c,0x20,0x00]
ori	#0x2000, %sr
; CHECK:      ori.w  #32768, %sr
; CHECK-SAME: encoding: [0x00,0x7c,0x80,0x00]
or.w	#0x8000, %sr
; CHECK:      ori.w  #1792, %sr
; CHECK-SAME: encoding: [0x00,0x7c,0x07,0x00]
or	#0x700, %sr
; CHECK:      andi.b  #254, %ccr
; CHECK-SAME: encoding: [0x02,0x3c,0x00,0xfe]
andi.b	#0xfe, %ccr
; CHECK:      andi.b  #-2, %ccr
; CHECK-SAME: encoding: [0x02,0x3c,0x00,0xfe]
andi	#-2, %ccr
; CHECK:      andi.b  #31, %ccr
; CHECK-SAME: encoding: [0x02,0x3c,0x00,0x1f]
and.b	#0x1f, %ccr
; CHECK:      andi.w  #63743, %sr
; CHECK-SAME: encoding: [0x02,0x7c,0xf8,0xff]
andi.w	#0xf8ff, %sr
; CHECK:      andi.w  #57343, %sr
; CHECK-SAME: encoding: [0x02,0x7c,0xdf,0xff]
andi	#0xdfff, %sr
; CHECK:      andi.w  #9984, %sr
; CHECK-SAME: encoding: [0x02,0x7c,0x27,0x00]
and.w	#0x2700, %sr
; CHECK:      eori.b  #4, %ccr
; CHECK-SAME: encoding: [0x0a,0x3c,0x00,0x04]
eori.b	#4, %ccr
; CHECK:      eori.b  #1, %ccr
; CHECK-SAME: encoding: [0x0a,0x3c,0x00,0x01]
eori	#1, %ccr
; CHECK:      eori.b  #2, %ccr
; CHECK-SAME: encoding: [0x0a,0x3c,0x00,0x02]
eor.b	#2, %ccr
; CHECK:      eori.w  #8192, %sr
; CHECK-SAME: encoding: [0x0a,0x7c,0x20,0x00]
eori.w	#0x2000, %sr
; CHECK:      eori.w  #32768, %sr
; CHECK-SAME: encoding: [0x0a,0x7c,0x80,0x00]
eori	#0x8000, %sr
; CHECK:      eori.w  #1792, %sr
; CHECK-SAME: encoding: [0x0a,0x7c,0x07,0x00]
eor.w	#0x700, %sr
