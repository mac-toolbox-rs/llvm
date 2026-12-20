; RUN: llvm-mc -triple=m68k -filetype=obj %s -o %t
; RUN: llvm-objdump -d -r %t | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68020 -filetype=obj %s -o %t.020
; RUN: llvm-objdump -d -r --mcpu=M68020 %t.020 | FileCheck %s --check-prefix=M68020
; RUN: not llvm-mc -triple=m68k -defsym=ERR=1 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR --implicit-check-not=error:

; A number as a branch target is the address of the target, as in GNU as:
; `bra 0x400` is a branch to address 0x400, resolved by a PC-relative
; relocation. It was taken as the displacement when its value was known as
; the line was parsed, so `.set x,0x400` before `bra x` gave 6000 0400, a
; branch to .+0x402, and the same `.set` after it gave R_68K_PC16
; *ABS*+0x400. Both orders now give the relocation, like a symbol defined in
; no section: the word form, or the long form on the 68020 (DBcc has only the
; word form).

.set	early, 0x400

; CHECK:      0: 60 00 00 00
; CHECK-NEXT: R_68K_PC16 *ABS*+0x400
; M68020:     0: 60 ff 00 00 00 00
; M68020-NEXT: R_68K_PC32 *ABS*+0x400
bra	early
; CHECK:      R_68K_PC16 *ABS*+0x400
; M68020:     R_68K_PC16 *ABS*+0x400
dbf	%d0, early
; CHECK:      R_68K_PC16 *ABS*+0x400
; M68020:     R_68K_PC32 *ABS*+0x400
bsr.w	early
; CHECK:      R_68K_PC16 *ABS*+0x400
; M68020:     R_68K_PC32 *ABS*+0x400
bra	late
; CHECK:      R_68K_PC16 *ABS*+0x400
; M68020:     R_68K_PC16 *ABS*+0x400
dbf	%d0, late
; CHECK:      R_68K_PC16 *ABS*+0x400
; M68020:     R_68K_PC32 *ABS*+0x400
bsr.w	late
; A literal number is the same.
; CHECK:      R_68K_PC16 *ABS*+0x400
; M68020:     R_68K_PC32 *ABS*+0x400
bra	0x400
; CHECK:      R_68K_PC16 *ABS*+0x12
; M68020:     R_68K_PC32 *ABS*+0x12
beq	0x12
; CHECK:      R_68K_PC16 *ABS*+0x400
; M68020:     R_68K_PC16 *ABS*+0x400
dbeq	%d1, 0x400
; Even a number that would fit a byte displacement, and 0 and -1.
; CHECK:      R_68K_PC16 *ABS*+0x4
; M68020:     R_68K_PC32 *ABS*+0x4
bra	4
; CHECK:      R_68K_PC16 *ABS*{{$}}
; M68020:     R_68K_PC32 *ABS*{{$}}
bsr.b	0
; CHECK:      R_68K_PC16 *ABS*-0x1
; M68020:     R_68K_PC32 *ABS*-0x1
bne	-1
; An address is 32 bits, signed or unsigned; 0xfffffffe is -2.
; CHECK:      R_68K_PC16 *ABS*-0x2
; M68020:     R_68K_PC32 *ABS*-0x2
bra	0xfffffffe

.set	late, 0x400

.ifdef ERR
; ERR: :[[@LINE+1]]:5: error: invalid operand for instruction
bra	0x100000000
.endif
