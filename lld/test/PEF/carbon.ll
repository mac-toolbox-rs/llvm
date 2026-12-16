; RUN: rm -rf %t && mkdir -p %t
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj %s -o %t/a.o
; RUN: pef-ld --pef %t/a.pef --verbose --imports %S/Inputs/imports.json \
; RUN:   %t/a.o | FileCheck %s
; RUN: pef-ld --pef %t/a.pef --verbose --imports %S/Inputs/imports.json \
; RUN:   --carbon %t/a.o | FileCheck %s --check-prefix=CARBON

;; CarbonLib is only searched with --carbon, and then before the others. A
;; Toolbox function that no library exports is one of the program's.
; CHECK: 1 imports from InterfaceLib
; CARBON: 1 imports from CarbonLib

target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

declare void @__imp_SysBeep(i16)
declare void @__imp_Local()

define void @Local() {
  ret void
}

define i32 @main() {
  call void @__imp_SysBeep(i16 1)
  call void @__imp_Local()
  ret i32 0
}
