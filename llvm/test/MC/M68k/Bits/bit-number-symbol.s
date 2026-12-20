; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -filetype=obj %s -o - \
; RUN:   | llvm-objdump -dr - | FileCheck %s --check-prefix=OBJ

; The bit number of btst, bset, bchg and bclr may be a symbol, which gets an
; 8-bit relocation at the low byte of its extension word, as in GNU as. The
; assembler stopped with "LLVM ERROR: Unsupported asm expression. Only
; absolute address can be placed here." instead.

; CHECK:      btst #sym, %d0
; CHECK-SAME: encoding: [0x08,0x00,0x00,A]
; CHECK-NEXT: fixup A - offset: 3, value: sym, kind: FK_Data_1
; OBJ:        08 00 00 00   btst #0, %d0
; OBJ-NEXT:   00000003: R_68K_8 sym
btst	#sym, %d0
; CHECK:      bset #sym+1, (%a0)
; CHECK-SAME: encoding: [0x08,0xd0,0x00,A]
; CHECK-NEXT: fixup A - offset: 3, value: sym+1, kind: FK_Data_1
; OBJ-NEXT:   08 d0 00 00   bset #0, (%a0)
; OBJ-NEXT:   00000007: R_68K_8 sym+0x1
bset	#sym+1, (%a0)
; A symbol defined later is resolved in place.
; OBJ-NEXT:   08 68 00 06 00 04   bchg #6, (4,%a0)
bchg	#later, (4,%a0)
; CHECK:      bclr #sym, -(%a1)
; CHECK-SAME: encoding: [0x08,0xa1,0x00,A]
; OBJ-NEXT:   08 a1 00 00   bclr #0, -(%a1)
; OBJ-NEXT:   00000011: R_68K_8 sym
bclr	#sym, -(%a1)
; CHECK:      btst #sym, (8,%pc)
; CHECK-SAME: encoding: [0x08,0x3a,0x00,A,0x00,0x08]
; OBJ-NEXT:   08 3a 00 00 00 08   btst #0, (8,%pc)
; OBJ-NEXT:   00000015: R_68K_8 sym
btst	#sym, (8,%pc)

later = 6
