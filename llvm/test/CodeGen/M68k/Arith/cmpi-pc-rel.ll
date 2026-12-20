; RUN: llc < %s -mtriple=m68k -mcpu=M68000 -relocation-model=pic \
; RUN:   | FileCheck %s --check-prefix=M68000
; RUN: llc < %s -mtriple=m68k -mcpu=M68010 -relocation-model=pic \
; RUN:   | FileCheck %s --check-prefix=M68000
; RUN: llc < %s -mtriple=m68k -mcpu=M68020 -relocation-model=pic \
; RUN:   | FileCheck %s --check-prefix=M68020

; A PC-relative destination of cmpi is new in the 68020. On the 68000 and the
; 68010 the address goes through a register.

@g = internal global i32 0

define i1 @cmp_global() {
; M68000-LABEL: cmp_global:
; M68000:       lea (g,%pc), %a0
; M68000-NEXT:  cmpi.l #5, (%a0)
; M68000-NEXT:  seq %d0
;
; M68020-LABEL: cmp_global:
; M68020:       cmpi.l #5, (g,%pc)
; M68020-NEXT:  seq %d0
  %v = load i32, ptr @g
  %c = icmp eq i32 %v, 5
  ret i1 %c
}
