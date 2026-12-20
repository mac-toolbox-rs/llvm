; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -filetype=obj %s -o %t
; RUN: llvm-objdump -d %t | FileCheck %s --check-prefix=OBJ
; RUN: not llvm-mc -triple=m68k --defsym=ERR=1 %s 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR

; CHECK: dbeq %d0, loop ; encoding: [0x57,0xc8,A,A]
; CHECK-NEXT: fixup A - offset: 2, value: loop, kind: FK_PCRel_2
; CHECK: dbf %d1, loop ; encoding: [0x51,0xc9,A,A]
; CHECK: dbf %d7, end ; encoding: [0x51,0xcf,A,A]
; CHECK: dbt %d2, loop ; encoding: [0x50,0xca,A,A]
; CHECK: dbhi %d3, loop ; encoding: [0x52,0xcb,A,A]
; CHECK: dble %d4, loop ; encoding: [0x5f,0xcc,A,A]

; The displacement is relative to the extension word.
; OBJ:      2: 57 c8 ff fc dbeq %d0, $fffc
; OBJ-NEXT: 6: 51 c9 ff f8 dbf %d1, $fff8
; OBJ-NEXT: a: 51 cf 00 0e dbf %d7, $e
; OBJ-NEXT: e: 50 ca ff f0 dbt %d2, $fff0
; OBJ-NEXT: 12: 52 cb ff ec dbhi %d3, $ffec
; OBJ-NEXT: 16: 5f cc ff e8 dble %d4, $ffe8
loop:
  nop
  dbeq %d0, loop
  ; dbra is dbf.
  dbra %d1, loop
  dbf %d7, end
  dbt %d2, loop
  dbhi %d3, loop
  dble %d4, loop
end:
  nop

.ifdef ERR
; ERR: :[[@LINE+1]]:6: error: invalid operand for instruction
dbeq %a0, loop
.endif
