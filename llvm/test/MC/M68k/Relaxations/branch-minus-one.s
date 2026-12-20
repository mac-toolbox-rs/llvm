; RUN: llvm-mc -triple=m68k -mcpu=M68020 -filetype=obj %s -o - \
; RUN:   | llvm-readelf -x .text - | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68000 -filetype=obj %s -o - \
; RUN:   | llvm-readelf -x .text - | FileCheck %s

; An 8-bit branch displacement of $FF means that a 32-bit displacement follows
; on the 68020 and later, as $00 means a 16-bit one. A displacement of -1 was
; encoded as $FF, so the 68020 read the next instruction as the displacement.
; Like GNU as, take the 16-bit format on every CPU. A displacement of -3 or +1
; still fits the 8-bit one.

; CHECK:      0x00000000 6000ffff 6700ffff 6100ffff 60fd6001
; CHECK-NEXT: 0x00000010 4e71 Nq
a:	bra	a + 1
b:	beq	b + 1
c:	bsr.b	c + 1
d:	bra	d - 1
e:	bra	e + 3
	nop
