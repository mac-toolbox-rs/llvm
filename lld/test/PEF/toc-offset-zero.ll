; RUN: rm -rf %t && split-file %s %t
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj %t/a.ll -o %t/a.o
; RUN: pef-ld -o %t/a.bin --debug-file %t/a.xcoff --imports %S/Inputs/imports.json %t/a.o
; RUN: llvm-objdump -d --no-show-raw-insn %t/a.xcoff | FileCheck %s --check-prefix=CODE
; RUN: llvm-objdump -s -j .text %t/a.xcoff | FileCheck %s --check-prefix=TABLE

;; The word that r2 points to is not used, so no TOC entry has the offset 0:
;; the type table of an exception table names a type by that offset, and 0 there
;; means catch (...). With one, catch (S &) would take every exception.

;; type is the first entry of the TOC.
; CODE-LABEL: <.main>:
; CODE:       lwz {{[0-9]+}}, 4(2)

;; The end of the exception table: the action, and the type table with the
;; offset of the entry for type.
; TABLE:      08000000 34010100
; TABLE-NEXT: {{^ [0-9a-f]+}} 00000004

;; r2 points 32 KiB into a TOC that is larger than that. There is an entry on
;; both sides of the word there, and none at it.
; RUN: %python %t/large.py > %t/large.ll
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj %t/large.ll -o %t/large.o
; RUN: pef-ld -o %t/large.bin --debug-file %t/large.xcoff --imports %S/Inputs/imports.json %t/large.o
; RUN: llvm-objdump -d --no-show-raw-insn %t/large.xcoff > %t/large.s
; RUN: FileCheck %s --check-prefix=LARGE < %t/large.s
; RUN: FileCheck %s --check-prefix=NONE < %t/large.s
; LARGE:     lwz {{[0-9]+}}, -32764(2)
; LARGE:     lwz {{[0-9]+}}, -4(2)
; LARGE:     lwz {{[0-9]+}}, 4(2)
; NONE-NOT:  , 0(2)

;--- a.ll
target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

@type = global i32 1

define void @thrower() noinline {
  ret void
}

define i32 @__gxx_personality_v0(...) {
  ret i32 0
}

define i32 @main() personality ptr @__gxx_personality_v0 {
  store volatile i32 2, ptr @type
  invoke void @thrower()
          to label %done unwind label %lpad

lpad:
  %l = landingpad { ptr, i32 }
          catch ptr @type
  ret i32 1

done:
  ret i32 0
}

;--- large.py
n = 9000
print('target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"')
print('target triple = "powerpc-apple-macos9"')
for i in range(n):
    print(f"@g{i} = global i32 {i}")
print("define i32 @main() {")
for i in range(n):
    print(f"  store volatile i32 1, ptr @g{i}")
print("  ret i32 0\n}")
