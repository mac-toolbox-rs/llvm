; RUN: llvm-mc -triple=m68k --mcpu=M68020 -motorola-integers -filetype=obj --position-independent < %s \
; RUN:     | llvm-objdump -d --mcpu=M68020 - | FileCheck %s
; RUN: llvm-mc -triple m68k --mcpu=M68020 -show-encoding --position-independent %s -o - \
; RUN:   | FileCheck -check-prefix=INSTR %s

; Branch relocations are relaxed as part of object layout, so -show-encoding still 
; shows them as 1-byte relocactions 

; CHECK-LABEL: <TIGHT>:
TIGHT:
	; CHECK: bra  .+129
	; INSTR: bra .LBB0_2 ; encoding: [0x60,A]
	bra	.LBB0_2
	.space 0x7F  ; i8::MAX
.LBB0_2:
	add.l	#0, %d0
	rts

; CHECK-LABEL: <RELAXED>:
RELAXED:
	; CHECK: bra  .+132
	; INSTR: bra .LBB1_2 ; encoding: [0x60,A]
	bra	.LBB1_2
	.space 0x80  ; Greater than i8::MAX
.LBB1_2:
	add.l	#0, %d0
	rts

; CHECK-LABEL: <RELAXED_32>:
RELAXED_32:
	; CHECK: 60 ff 00 00 80 04 bra .+32774
	; INSTR: bra .LBB2_1 ; encoding: [0x60,A]
	bra	.LBB2_1
	.space 0x8000  ; Greater than i16::MAX.
.LBB2_1:
	add.l	#0, %d0
	rts

; CHECK-LABEL: <ZERO>:
ZERO:
	; CHECK: bra  .+4
	; INSTR: bra .LBB3_1 ; encoding: [0x60,A]
	bra	.LBB3_1
.LBB3_1:
	add.l	#0, %d0
	rts

