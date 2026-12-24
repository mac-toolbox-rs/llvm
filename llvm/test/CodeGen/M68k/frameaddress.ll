; RUN: llc < %s -mtriple=m68k-linux -verify-machineinstrs | FileCheck %s

define ptr @frame0() nounwind {
; CHECK-LABEL: frame0:
; CHECK: link.w %a6, #0
; CHECK: move.l %a6, %a0
; CHECK: unlk %a6
  %a = call ptr @llvm.frameaddress.p0(i32 0)
  ret ptr %a
}

define ptr @frame1() nounwind {
; CHECK-LABEL: frame1:
; CHECK: link.w %a6, #0
; CHECK: move.l (%a6), %a0
; CHECK: unlk %a6
  %a = call ptr @llvm.frameaddress.p0(i32 1)
  ret ptr %a
}

define ptr @return0() nounwind {
; CHECK-LABEL: return0:
; CHECK: link.w %a6, #0
; CHECK: move.l (4,%a6), %a0
; CHECK: unlk %a6
  %a = call ptr @llvm.returnaddress(i32 0)
  ret ptr %a
}

declare ptr @llvm.frameaddress.p0(i32)
declare ptr @llvm.returnaddress(i32)
