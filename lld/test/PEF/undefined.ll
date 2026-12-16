; RUN: rm -rf %t && mkdir -p %t
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj -function-sections %s -o %t/a.o
; RUN: not pef-ld -o %t/a.bin %t/a.o --imports %S/Inputs/imports.json 2>&1 \
; RUN:   | FileCheck %s --check-prefix=NOMAIN
; RUN: not pef-ld -o %t/a.bin %t/a.o --entry f \
; RUN:   --imports %S/Inputs/imports.json 2>&1 | FileCheck %s
; RUN: not pef-ld -o %t/a.bin %t/a.o --entry f 2>&1 \
; RUN:   | FileCheck %s --check-prefix=NOLIB
; RUN: not pef-ld -o %t/a.bin %t/a.o %t/a.o --entry f 2>&1 \
; RUN:   | FileCheck %s --check-prefix=DUP
; RUN: pef-ld -o %t/a.bin %t/a.o --entry g --imports %S/Inputs/imports.json
; RUN: not pef-ld -o %t/a.bin %t/a.o --entry g --no-gc-sections \
; RUN:   --imports %S/Inputs/imports.json 2>&1 | FileCheck %s

; NOMAIN: error: entry point main is not defined

;; NewPtr is an import. Without the import index it is undefined too.
; CHECK-NOT: NewPtr
; CHECK: error: undefined symbol: .missing
; NOLIB-DAG: error: undefined symbol: .missing
; NOLIB-DAG: error: undefined symbol: .NewPtr

; DUP: error: duplicate symbol: .f

;; An undefined symbol is an error only where code that stays uses it: g
;; links, unless the linker keeps f too.

target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

declare i32 @missing()
declare ptr @NewPtr(i32)

define i32 @f() {
  %p = call ptr @NewPtr(i32 4)
  %r = call i32 @missing()
  ret i32 %r
}

define i32 @g() {
  ret i32 0
}
