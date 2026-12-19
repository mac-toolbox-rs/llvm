; RUN: split-file %s %t
; RUN: not --crash llc -mtriple=m68k-apple-macos -o /dev/null %t/c.ll 2>&1 | FileCheck %s
; RUN: not --crash llc -mtriple=m68k-apple-macos -o /dev/null %t/fast.ll 2>&1 | FileCheck %s
; RUN: llc -mtriple=m68k-apple-macos -verify-machineinstrs -o - %t/explicit.ll | FileCheck %s --check-prefix=EXPLICIT

; A result too big for the return registers is returned through a
; temporary in the caller's frame (sret demotion). A musttail call of such a
; function would jump away from the frame that holds the temporary, so it
; cannot be lowered; it used to pass a pointer below the stack pointer and
; lose the result. A musttail call that passes its own sret argument on
; still works.

; CHECK: LLVM ERROR: failed to perform tail call elimination on a call site marked musttail

;--- c.ll
%S = type { i32, i32, i32, i32, i32 }
declare %S @demc(i32)

define %S @mt(i32 %x) {
  %v = musttail call %S @demc(i32 %x)
  ret %S %v
}

;--- fast.ll
%S = type { i32, i32, i32, i32, i32 }
declare fastcc %S @demf(i32)

define fastcc %S @mt(i32 %x) {
  %v = musttail call fastcc %S @demf(i32 %x)
  ret %S %v
}

;--- explicit.ll
%S = type { i32, i32, i32, i32, i32 }
declare void @ext_c(ptr sret(%S), i32)
declare fastcc void @ext_f(ptr sret(%S), i32)

; EXPLICIT-LABEL: mt_c:
; EXPLICIT: jmp ext_c
define void @mt_c(ptr sret(%S) %r, i32 %x) {
  musttail call void @ext_c(ptr sret(%S) %r, i32 %x)
  ret void
}

; EXPLICIT-LABEL: mt_f:
; EXPLICIT: jmp ext_f
define fastcc void @mt_f(ptr sret(%S) %r, i32 %x) {
  musttail call fastcc void @ext_f(ptr sret(%S) %r, i32 %x)
  ret void
}
