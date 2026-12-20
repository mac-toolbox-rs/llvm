; RUN: not llvm-mc -triple=m68k -mcpu=M68020 -filetype=obj %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:
; RUN: not llvm-mc -triple=m68k -mcpu=M68000 -filetype=obj %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:

; @GOTPCREL and @PLT give PC-relative relocations, and @GOTOFF and the TLS
; specifiers give ones that are not. A specifier in an operand of the other
; kind hit an assertion (@GOTOFF in a PC-relative operand) or gave a
; relocation that computes the wrong value.

; CHECK: :[[@LINE+1]]:5: error: this relocation specifier cannot be used in a PC-relative operand
bra	sym@GOTOFF
; CHECK: :[[@LINE+1]]:6: error: this relocation specifier cannot be used in a PC-relative operand
lea	(sym@GOTOFF,%pc,%d0), %a0
; CHECK: :[[@LINE+1]]:6: error: this relocation specifier cannot be used in a PC-relative operand
lea	(sym@TPOFF,%pc), %a0
; CHECK: :[[@LINE+1]]:9: error: this relocation specifier cannot be used in a PC-relative operand
move.l	(sym@TLSGD,%pc), %a0
; CHECK: :[[@LINE+1]]:9: error: this relocation specifier can only be used in a PC-relative operand
move.l	#sym@PLT, %d0
; CHECK: :[[@LINE+1]]:9: error: this relocation specifier can only be used in a PC-relative operand
move.l	#sym@GOTPCREL, %d0
; CHECK: :[[@LINE+1]]:7: error: this relocation specifier can only be used in a PC-relative operand
.long	sym@PLT

; These are fine.
jsr	(sym@PLT,%pc)
move.l	(sym@GOTPCREL,%pc), %a0
move.l	(sym@GOTOFF,%a5), %a0
lea	(sym@TLSGD,%a5), %a0
.long	sym@GOTOFF
