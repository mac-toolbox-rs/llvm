; RUN: rm -rf %t && mkdir -p %t
; RUN: llc -mtriple=m68k-apple-macos -filetype=obj -function-sections \
; RUN:   -data-sections %s -o %t/a.o
; RUN: env SOURCE_DATE_EPOCH=0 code-ld -o %t/a.bin --code %t/a.code \
; RUN:   --map %t/a.map %t/a.o --verbose | FileCheck %s --check-prefix=MSG
; RUN: FileCheck %s --check-prefix=MAP --input-file %t/a.map
; RUN: od -A d -t x1 %t/a.code | FileCheck %s --check-prefix=CODE
; RUN: od -A d -t x1 %t/a.bin | FileCheck %s --check-prefix=BIN
;; With --code alone no Mac file is written.
; RUN: code-ld --code %t/b.code %t/a.o && cmp %t/a.code %t/b.code
; RUN: code-ld -o %t/c.bin --code %t/c.code --no-gc-sections --map %t/c.map \
; RUN:   %t/a.o
; RUN: FileCheck %s --check-prefix=NOGC --input-file %t/c.map
; RUN: env SOURCE_DATE_EPOCH=0 code-ld -o %t/d.bin --code %t/d.code \
; RUN:   --code-resource INIT,128 %t/a.o --verbose \
; RUN:   | FileCheck %s --check-prefix=RES
; RUN: od -A d -t x1 %t/d.code | FileCheck %s --check-prefix=RESCODE

; MSG: 108 bytes in CODE 1
; RES: 104 bytes in INIT,128

;; __start is first, unused is removed with its frame description, and the
;; pointer to main in the data is listed in the table after the image.
; MAP: 00000000 a __eh_frame_hdr_start
; MAP: 00000000 r __start
; MAP-NEXT: 00000014 r main
; MAP-NEXT: 00000018 r __eh_frame_start
; MAP-NEXT: 00000058 r __eh_frame_end
; MAP-NOT: unused
; MAP: 0000005c r __init_array_start
; MAP: 0000005c r pointer
; MAP-NEXT: 00000060 a __reloc_table
; NOGC: r unused

;; CODE 1: the jump table header (first entry 0, 1 entry), then the image,
;; which ends with the pointer (the address of main), the count 1 and the
;; offset of the pointer.
; CODE: 0000000 00 00 00 01 9f fc
; CODE: 0000096 00 00 00 14 00 00 00 01 00 00 00 5c
; CODE-NEXT: 0000108
;; The code resource is the image alone.
; RESCODE: 0000000 9f fc
; RESCODE: 0000096 00 00 00 01 00 00 00 5c
; RESCODE-NEXT: 0000104

;; MacBinary: the name, the type and creator, and CODE and SIZE resources.
; BIN: 0000000 00 01 61 00
; BIN: 41 50 50 4c 3f 3f 3f 3f
; BIN: 43 4f 44 45
; BIN: 53 49 5a 45

target triple = "m68k-apple-macos"

@pointer = global ptr @main

define void @__start() {
  %f = load ptr, ptr @pointer
  %r = call i32 %f()
  ret void
}

define i32 @main() {
  ret i32 0
}

define i32 @unused() {
  ret i32 1
}
