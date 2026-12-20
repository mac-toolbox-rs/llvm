; RUN: llvm-mc -triple=m68k -motorola-integers -filetype=obj < %s \
; RUN:     | llvm-objdump -d - | FileCheck %s

; CHECK-LABEL: <TIGHT>:
TIGHT:
  ; CHECK: bsr.w   .+124
	bsr.w	.LBB0_2
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
.LBB0_2:
	add.l	#0, %d0
	rts

; CHECK-LABEL: <RELAXED>:
RELAXED:
  ; CHECK: bsr.w   .+134
	bsr.b	.LBB1_2
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
	move.l	$0, $0
.LBB1_2:
	add.l	#0, %d0
	rts

; CHECK-LABEL: <ZERO>:
ZERO:
  ; CHECK: bsr.w    .+4
	bsr.w	.LBB2_1
.LBB2_1:
	add.l	#0, %d0
	rts

; A displacement of 0 in the byte of bsr.b means a word displacement follows.
; CHECK-LABEL: <ZERO_BYTE>:
ZERO_BYTE:
  ; CHECK: bsr.w    .+4
	bsr.b	.LBB3_1
.LBB3_1:
	add.l	#0, %d0
	rts
