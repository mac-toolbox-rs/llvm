; RUN: rm -rf %t && mkdir -p %t
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj %s -o %t/a.o
; RUN: env SOURCE_DATE_EPOCH=0 pef-ld -o %t/a.bin --pef %t/a.pef %t/a.o \
; RUN:   --size 512 --min-size 256 --stack 65536 --stack-paint \
; RUN:   --background-only --type appe
; RUN: od -A d -t x1 %t/a.pef | FileCheck %s --check-prefix=DATA
; RUN: od -A d -t x1 %t/a.bin | FileCheck %s --check-prefix=RSRC
; RUN: not pef-ld -o %t/b.bin %t/a.o --stack 100 2>&1 \
; RUN:   | FileCheck %s --check-prefix=SMALL
; RUN: not pef-ld -o %t/b.bin %t/a.o --size 64 --min-size 128 2>&1 \
; RUN:   | FileCheck %s --check-prefix=MIN
; RUN: not pef-ld -o %t/b.bin %t/a.o --size 64 --stack 65536 2>&1 \
; RUN:   | FileCheck %s --check-prefix=FIT
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj -function-sections \
; RUN:   -data-sections %s -o %t/s.o
; RUN: not pef-ld -o %t/b.bin %t/s.o --entry other --stack-paint 2>&1 \
; RUN:   | FileCheck %s --check-prefix=PAINT

;; The C library's stack configuration: 'STAK', then the size and the flags,
;; which the linker writes.
; DATA: 53 54 41 4b 00 01 00 00 00 00 00 01

;; The cfrg resource asks for the same stack, and the SIZE resource has the
;; two partition sizes and onlyBackground.
; RSRC: 70 77 70 63 00 00 00 00 00 00 00 00{{$}}
; RSRC-NEXT: {{^[0-9]+}} 00 00 00 00 00 01 00 00
; RSRC: 1c c0 00 08 00 00 00 04 00 00

; SMALL: error: --stack 100: the stack must be at least 16384 bytes
; MIN: error: --min-size 128: the minimum partition must be from 1 to --size (64) KiB
; FIT: error: a partition of 64 KiB cannot hold the program's data section ({{[0-9]+}} bytes), the stack (65536 bytes) and 32 KiB of heap: give --size (and --min-size) of at least 97 KiB, or a smaller --stack
; PAINT: error: --stack-paint needs the C library (its __mac_stack_config)

target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

@__mac_stack_config = global [3 x i32] [i32 1398030667, i32 0, i32 0]

define i32 @main() {
  %p = load i32, ptr @__mac_stack_config
  ret i32 %p
}

define i32 @other() {
  ret i32 0
}
