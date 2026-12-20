; RUN: not llvm-mc -triple=m68k -show-encoding %s 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:

; The bit number of btst, bset, bchg and bclr is a byte in its extension
; word. For a data register the operation is a long word one, and a constant
; bit number was accepted up to 2^32 and cut to its low byte: `btst #256,%d0`
; was silently `btst #0,%d0`. GNU as rejects it. The byte operations on
; memory already took only a byte.

; CHECK: :[[@LINE+1]]:6: error: invalid operand for instruction
btst	#256, %d0
; CHECK: :[[@LINE+1]]:6: error: invalid operand for instruction
bset	#0x10000, %d1
; CHECK: :[[@LINE+1]]:6: error: invalid operand for instruction
bchg	#-129, %d2
; CHECK: :[[@LINE+1]]:6: error: invalid operand for instruction
btst	#256, (%a0)

; CHECK: btst #255, %d0
; CHECK-SAME: encoding: [0x08,0x00,0x00,0xff]
btst	#255, %d0
; CHECK: bclr #31, %d7
; CHECK-SAME: encoding: [0x08,0x87,0x00,0x1f]
bclr	#31, %d7
; CHECK: btst #-1, %d0
; CHECK-SAME: encoding: [0x08,0x00,0x00,0xff]
btst	#-1, %d0
