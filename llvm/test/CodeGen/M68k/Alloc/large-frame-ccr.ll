; RUN: llc < %s -mtriple=m68k -mcpu=M68000 -O0 -verify-machineinstrs | FileCheck %s
; RUN: llc < %s -mtriple=m68k -mcpu=M68020 -O0 -verify-machineinstrs | FileCheck %s

; In a frame of more than 32 KB, an access to a far object forms its address
; with movea and adda. At -O0 that comes between a compare and its branch. The
; two instructions leave the condition codes alone, and must be modelled so:
; otherwise the branch reads a CCR that the machine verifier takes for dead,
; and a later pass could rely on that.

declare void @g(ptr)

define i32 @cmp_select(i32 %i, i32 %j) nounwind {
; CHECK-LABEL: cmp_select:
; CHECK:       cmpi.l #7, %d0
; CHECK-NEXT:  move.l %sp, %a0
; CHECK-NEXT:  adda.l #{{[0-9]+}}, %a0
; CHECK-NEXT:  move.l %sp, %a1
; CHECK-NEXT:  adda.l #{{[0-9]+}}, %a1
; CHECK-NOT:   {{(cmp|add|sub|tst|move)[i.]}}
; CHECK:       beq
  %c = alloca i32
  %a = alloca [40000 x i8]
  call void @g(ptr %a)
  call void @g(ptr %c)
  %x = load volatile i32, ptr %c
  %cmp = icmp eq i32 %x, 7
  %s = select i1 %cmp, i32 %i, i32 %j
  ret i32 %s
}
