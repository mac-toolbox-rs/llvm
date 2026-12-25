; RUN: rm -rf %t && mkdir -p %t
; RUN: llc -mtriple=m68k-apple-macos -filetype=obj -function-sections %s -o %t/a.o
; RUN: not code-ld -o %t/a.bin %t/a.o 2>&1 | FileCheck %s
; RUN: not code-ld -o %t/a.bin %t/a.o %t/a.o 2>&1 \
; RUN:   | FileCheck %s --check-prefix=DUP
; RUN: not code-ld %t/a.o 2>&1 | FileCheck %s --check-prefix=NOOUT
; RUN: echo 'target triple = "m68k-apple-macos"' > %t/m.ll
; RUN: echo 'define i32 @main() { ret i32 0 }' >> %t/m.ll
; RUN: llc -filetype=obj %t/m.ll -o %t/m.o
; RUN: not code-ld -o %t/a.bin %t/m.o 2>&1 | FileCheck %s --check-prefix=START
; RUN: echo 'define i32 @missing() { ret i32 0 }' >> %t/m.ll
; RUN: llc -filetype=obj %t/m.ll -o %t/m2.o
; RUN: code-ld -o %t/a.bin %t/a.o %t/m2.o --size 16 2>&1 \
; RUN:   | FileCheck %s --check-prefix=FIT --implicit-check-not=error:
; RUN: not code-ld -o %t/a.bin %t/a.o %t/m2.o --stack 65536 2>&1 \
; RUN:   | FileCheck %s --check-prefix=STACK

; CHECK: error: undefined symbol: missing
; CHECK-NEXT: >>> referenced by {{.*}}a.o
; DUP: error: duplicate symbol: __start
; STACK: error: --stack and --stack-paint need the C library (its __mac_stack_config), which sets the stack at start-up
; NOOUT: error: no output file: give -o or --code
; START: error: __start must come first (put start.o first)
; FIT: warning: a partition of 16 KiB cannot hold the program ({{[0-9]+}} bytes), 32 KiB of heap: give --size of at least 33 KiB

target triple = "m68k-apple-macos"

declare i32 @missing()

define void @__start() {
  %r = call i32 @missing()
  ret void
}
