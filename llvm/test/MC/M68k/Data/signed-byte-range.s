; RUN: not llvm-mc -triple=m68k -filetype=obj %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=error:
; RUN: llvm-mc -triple=m68k -filetype=obj --defsym=INRANGE=1 %s -o - \
; RUN:   | llvm-objdump -d - | FileCheck %s --check-prefix=OK

; The data of moveq and the displacement of (d8,An,Xn) are bytes that the CPU
; sign-extends. A value resolved at the end of assembly was allowed to fit as
; an unsigned byte, so `moveq #y,%d0` with y = 200 was silently #-56, and the
; displacement 200 went backwards. GNU as rejects both. A 16-bit displacement
; may still be given unsigned, as in GNU as.

.ifdef INRANGE
; OK:      70 80   moveq #-128, %d0
; OK-NEXT: 72 7f   moveq #127, %d1
; OK-NEXT: 20 30 18 80   move.l (-128,%a0,%d1), %d0
; OK-NEXT: 20 30 18 7f   move.l (127,%a0,%d1), %d0
; OK-NEXT: 20 28 9c 40   move.l (-25536,%a0), %d0
moveq	#lo, %d0
moveq	#hi, %d1
move.l	(lo,%a0,%d1), %d0
move.l	(hi,%a0,%d1), %d0
move.l	(w,%a0), %d0
lo = -128
hi = 127
w = 40000
.else
; CHECK: :[[@LINE+1]]:8: error: fixup value out of range
moveq	#y, %d0
; CHECK: :[[@LINE+1]]:8: error: fixup value out of range
moveq	#z, %d0
; CHECK: :[[@LINE+1]]:9: error: fixup value out of range
move.l	(y,%a0,%d1), %d0
; CHECK: :[[@LINE+1]]:9: error: fixup value out of range
move.l	(z,%a1,%a2.w), %d0
y = 200
z = -129
.endif
