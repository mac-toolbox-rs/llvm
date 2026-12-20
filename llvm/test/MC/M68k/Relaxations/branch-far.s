; RUN: not llvm-mc -triple=m68k -mcpu=M68000 -filetype=obj %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR --implicit-check-not=error:
; RUN: not llvm-mc -triple=m68k -mcpu=M68010 -filetype=obj %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR --implicit-check-not=error:
; RUN: llvm-mc -triple=m68k -mcpu=M68020 -filetype=obj %s -o - \
; RUN:   | llvm-objdump -d --mcpu=M68020 - | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68060 -filetype=obj %s -o - \
; RUN:   | llvm-objdump -d --mcpu=M68060 - | FileCheck %s

; A branch more than 32 KB from its target. The 68000 and 68010 have no 32-bit
; displacement, so this is an error there; it crashed the assembler in branch
; relaxation instead ("Cannot relax the instruction, value does not fit"). The
; 68020 and later (the 68060 too, which relaxation did not know) take the
; 32-bit form.

; ERR: :[[@LINE+2]]:6: error: fixup value out of range
; CHECK:      0: 60 ff 00 00 9c 50
	bra	far
; ERR: :[[@LINE+2]]:6: error: fixup value out of range
; CHECK-NEXT: 6: 67 ff 00 00 9c 4a
	beq	far
; ERR: :[[@LINE+2]]:8: error: fixup value out of range
; CHECK-NEXT: c: 61 ff 00 00 9c 44
	bsr.b	far
	.space	40000
far:
	rts
