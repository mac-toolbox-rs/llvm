; RUN: not llvm-mc -triple=m68k -filetype=obj %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:
; RUN: not llvm-mc -triple=m68k -mcpu=M68020 -filetype=obj %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:
; RUN: llvm-mc -triple=m68k -filetype=obj --defsym=INRANGE=1 %s -o - \
; RUN:   | llvm-objdump -dr - | FileCheck %s --check-prefix=OK

; The displacement of (d16,An) is a word that the CPU sign-extends. A value
; resolved at the end of assembly was allowed to fit as an unsigned word, so
; (y,%a0) with y = 40000 set later was silently (-25536,%a0), as a constant
; (40000,%a0) is not. It must now fit as a signed word, and the relocation of
; a symbol is unchanged.

.ifdef INRANGE
; OK:      20 28 80 00   move.l (-32768,%a0), %d0
; OK-NEXT: 20 28 7f ff   move.l (32767,%a0), %d0
; OK-NEXT: 21 40 7f ff   move.l %d0, (32767,%a0)
; OK-NEXT: 20 28 00 00   move.l (0,%a0), %d0
; OK-NEXT: R_68K_16 sym
; OK-NEXT: 20 2d 00 00   move.l (0,%a5), %d0
; OK-NEXT: R_68K_GOTOFF16 sym
move.l	(lo,%a0), %d0
move.l	(hi,%a0), %d0
move.l	%d0, (hi,%a0)
move.l	(sym,%a0), %d0
move.l	(sym@GOTOFF,%a5), %d0
lo = -32768
hi = 32767
.else
; CHECK: :[[@LINE+1]]:9: error: fixup value out of range
move.l	(y,%a0), %d0
; CHECK: :[[@LINE+1]]:6: error: fixup value out of range
lea	(y,%a1), %a2
; CHECK: :[[@LINE+1]]:14: error: fixup value out of range
move.l	%d0, (y,%a0)
; CHECK: :[[@LINE+1]]:9: error: fixup value out of range
move.l	(z,%a0), %d0
; CHECK: :[[@LINE+1]]:10: error: fixup value out of range
move.l	(b-a,%a0), %d0
a:
.space	40000
b:
y = 40000
z = -32769
.endif
