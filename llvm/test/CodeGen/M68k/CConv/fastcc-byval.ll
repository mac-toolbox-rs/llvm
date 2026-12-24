; RUN: llc < %s -mtriple=m68k-linux -verify-machineinstrs | FileCheck %s

;; A byval argument is a copy, with fastcc too: @callee writes to it, and @caller
;; uses its own object afterwards.

%struct = type { i32, i32 }

define internal fastcc i32 @callee(ptr byval(%struct) align 4 %p, i32 %a) nounwind noinline {
; CHECK-LABEL: callee:
; CHECK: move.l %d0, ([[#]],%sp)
; CHECK: rts
  store i32 %a, ptr %p, align 4
  %r = call i32 @use(ptr %p)
  ret i32 %r
}

define i32 @caller(ptr byval(%struct) align 4 %p) nounwind {
; CHECK-LABEL: caller:
; CHECK-NOT: lea {{.*}}, %a0
; CHECK-DAG: move.l ({{[0-9]+}},%sp), (4,%sp)
; CHECK-DAG: move.l ({{[0-9]+}},%sp), (%sp)
; CHECK: jsr callee
  %x = call fastcc i32 @callee(ptr byval(%struct) align 4 %p, i32 1)
  %y = load i32, ptr %p, align 4
  %z = add i32 %x, %y
  ret i32 %z
}

declare i32 @use(ptr)
