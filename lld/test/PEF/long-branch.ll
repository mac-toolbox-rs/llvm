; RUN: llc -mtriple=powerpc-apple-macos9 -function-sections -filetype=obj %s -o %t.o
; RUN: pef-ld -o %t.bin --debug-file %t.xcoff --imports %S/Inputs/imports.json %t.o
; RUN: llvm-objdump -d --no-show-raw-insn %t.xcoff | FileCheck %s

;; A branch reaches 32 MiB. A call of a function that is farther away goes
;; through a thunk, which loads the address from the TOC. Two calls of the same
;; function share it, and a near call has none.

target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

; CHECK-LABEL: <.main>:
; CHECK:       bl 0x[[#%x,THUNK:]]
; CHECK:       bl 0x[[#THUNK]]
; CHECK:       bl {{.*}} <.near>
define i32 @main() {
  %a = call i32 @far()
  %b = call i32 @far()
  %c = call i32 @near()
  call void @pad1()
  call void @pad2()
  %d = add i32 %a, %b
  %e = add i32 %c, %d
  ret i32 %e
}

define i32 @near() noinline optnone {
  ret i32 2
}

define void @pad1() {
  call void asm ".space 20000000", ""()
  ret void
}

define void @pad2() {
  call void asm ".space 20000000", ""()
  ret void
}

define i32 @far() noinline optnone {
  ret i32 1
}
