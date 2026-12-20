; RUN: llvm-mc -triple=m68k -mcpu=M68020 -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -mcpu=M68020 -filetype=obj %s -o - \
; RUN:   | llvm-objdump -dr --mcpu=M68020 - | FileCheck %s --check-prefix=OBJ

; The displacement of link may be a symbol, which gets a 16-bit (link.w) or
; 32-bit (link.l) relocation, as in GNU as. The assembler stopped with "LLVM
; ERROR: Unsupported asm expression. Only absolute address can be placed
; here." instead, also for a displacement defined later in the file.

; CHECK:      link.w %a6, #sym
; CHECK-SAME: encoding: [0x4e,0x56,A,A]
; CHECK-NEXT: fixup A - offset: 2, value: sym, kind: FK_Data_2
; OBJ:        4e 56 00 00   link.w %a6, #0
; OBJ-NEXT:   00000002: R_68K_16 sym
link.w	%a6, #sym
; OBJ-NEXT:   4e 52 ff ec   link.w %a2, #65516
link.w	%a2, #later
; CHECK:      link.l %a6, #sym+4
; CHECK-SAME: encoding: [0x48,0x0e,A,A,A,A]
; CHECK-NEXT: fixup A - offset: 2, value: sym+4, kind: FK_Data_4
; OBJ-NEXT:   48 0e 00 00 00 00   link.l %a6, #0
; OBJ-NEXT:   0000000a: R_68K_32 sym+0x4
link.l	%a6, #sym+4
; OBJ-NEXT:   48 09 ff ff ff ec   link.l %a1, #4294967276
link.l	%a1, #later
; CHECK:      link.l %a5, #-100000
; CHECK-SAME: encoding: [0x48,0x0d,0xff,0xfe,0x79,0x60]
; OBJ-NEXT:   48 0d ff fe 79 60   link.l %a5, #4294867296
link.l	%a5, #-100000

later = -20
