; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s --implicit-check-not=error:

; A relocation specifier with no symbol before it asked MCContext for a symbol
; with an empty name and hit the assertion "Normal symbols cannot be
; unnamed!". This is in the target-independent expression parser.

; CHECK: :[[@LINE+1]]:7: error: expected a symbol reference
.long	@TLSGD
; CHECK: :[[@LINE+1]]:7: error: expected a symbol reference
.long	@plt
; CHECK: :[[@LINE+1]]:12: error: expected a symbol reference
move.l	#gd-@TLSGD, %d0
; CHECK: :[[@LINE+1]]:13: error: expected a symbol reference
move.l	(dst%@GOTPCREL,%pc), %d0
