; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -filetype=obj %s -o - \
; RUN:   | llvm-objdump -dr - | FileCheck %s --check-prefix=OBJ

; The data of moveq may be a symbol, which gets an 8-bit relocation at its
; byte, as in GNU as. The assembler stopped with "LLVM ERROR: Unsupported asm
; expression. Only absolute address can be placed here." instead.

; CHECK:      moveq #sym, %d2
; CHECK-SAME: encoding: [0x74,A]
; CHECK-NEXT: fixup A - offset: 1, value: sym, kind: fixup_M68k_SData8
; OBJ:        74 00         moveq #0, %d2
; OBJ-NEXT:   00000001: R_68K_8 sym
moveq	#sym, %d2
; CHECK:      moveq #sym+4, %d1
; CHECK-SAME: encoding: [0x72,A]
; CHECK-NEXT: fixup A - offset: 1, value: sym+4, kind: fixup_M68k_SData8
; OBJ-NEXT:   72 00         moveq #0, %d1
; OBJ-NEXT:   00000003: R_68K_8 sym+0x4
moveq	#sym+4, %d1
; A symbol defined later is resolved in place.
; OBJ-NEXT:   7e fb         moveq #-5, %d7
moveq	#later, %d7
; CHECK:      moveq #-128, %d3
; CHECK-SAME: encoding: [0x76,0x80]
; OBJ-NEXT:   76 80         moveq #-128, %d3
moveq	#-128, %d3

later = -5
