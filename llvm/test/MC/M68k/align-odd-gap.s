; An odd number of bytes in a code section followed by an alignment used to
; make the assembler loop forever, looking for padding that is a multiple of
; the two-byte nop. The odd byte is now a zero, and the rest of the gap is
; nops.
; RUN: llvm-mc -triple m68k -filetype=obj %s -o - \
; RUN:   | llvm-readelf -x .text - | FileCheck %s

; CHECK:      0x00000000 61626300 4e750100 4e750100 4e714e71
; CHECK-NEXT: 0x00000010 4e750100 00000000 00000000 00000000
; CHECK-NEXT: 0x00000020 4e756162 00004e75

	.ascii	"abc"
	.align	2
	rts
	.byte	1
	.p2align 2
	rts
	.byte	1
	.balign	8
	rts
	.byte	1
	.balign	16, 0
	rts
	.asciz	"ab"
	.p2align 1
	rts
