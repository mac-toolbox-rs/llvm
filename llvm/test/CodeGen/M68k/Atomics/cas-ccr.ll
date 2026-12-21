; RUN: llc -mtriple=m68k -mcpu=M68020 -verify-machineinstrs < %s | FileCheck %s

; CAS sets the condition codes, so it must not come between an instruction that
; sets them and the one that uses the result. The scheduler put the second CAS
; here between the compare of @word and its scs.

@byte = global i8 0
@word = global i32 0

declare void @out(i8)

define i64 @compare_across_cas(i64 %a) nounwind {
; CHECK-LABEL: compare_across_cas:
; CHECK:         cas.b
; CHECK:         jsr out
; CHECK-NEXT:    cmpi.l #16777216, (word,%pc)
; CHECK-NEXT:    scs %d0
; CHECK-NEXT:    cas.b
  %r1 = cmpxchg ptr @byte, i8 1, i8 1 seq_cst monotonic
  %old1 = extractvalue { i8, i1 } %r1, 0
  %ok1 = extractvalue { i8, i1 } %r1, 1
  call void @out(i8 %old1)
  %v = load i32, ptr @word
  %small = icmp ult i32 %v, 16777216
  %neg = sext i1 %small to i64
  %x = select i1 %ok1, i64 1, i64 %a
  %sum = add i64 %x, %neg
  %r2 = cmpxchg ptr @byte, i8 1, i8 1 seq_cst monotonic
  %old2 = extractvalue { i8, i1 } %r2, 0
  %ok2 = extractvalue { i8, i1 } %r2, 1
  %res = select i1 %ok2, i64 1, i64 %sum
  call void @out(i8 %old2)
  ret i64 %res
}
