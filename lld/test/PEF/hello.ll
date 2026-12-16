; RUN: rm -rf %t && mkdir -p %t
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj -function-sections %s -o %t/hello.o
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj %S/Inputs/lib1.ll -o %t/lib1.o
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj %S/Inputs/unused.ll -o %t/unused.o
; RUN: llvm-ar --format=bigarchive rcs %t/libt.a %t/lib1.o %t/unused.o
; RUN: env SOURCE_DATE_EPOCH=0 pef-ld -o %t/Hello.bin --pef %t/hello.pef \
; RUN:   --map %t/hello.map --verbose --imports %S/Inputs/imports.json \
; RUN:   --creator TEST %t/hello.o -L%t -lt | FileCheck %s --check-prefix=MSG
; RUN: FileCheck %s --check-prefix=MAP --implicit-check-not=dead \
; RUN:   --implicit-check-not=never_used < %t/hello.map
; RUN: od -A d -t x1 -N 40 %t/hello.pef | FileCheck %s --check-prefix=HDR
; RUN: od -A d -t x1 -j 40 -N 84 %t/hello.pef | FileCheck %s --check-prefix=SEC
; RUN: od -A d -t x1 -N 128 %t/Hello.bin | FileCheck %s --check-prefix=BIN

;; lib1.o is taken from the archive for helper (its descriptor); unused.o is not. Two
;; functions are imported, from two libraries.
; MSG: linking lib1.o of {{.*}}libt.a
; MSG: 2 imports from InterfaceLib, ThreadsLib

;; The function that nothing calls is removed. Each imported function that
;; the code calls has glue.
; MAP-DAG: code {{[0-9a-f]+}} {{[0-9a-f]+}} .main
; MAP-DAG: code {{[0-9a-f]+}} {{[0-9a-f]+}} {{.*}}libt.a(lib1.o)
; MAP-DAG: data {{[0-9a-f]+}} 00000004 counter
; MAP-DAG: data {{[0-9a-f]+}} 00000004 table
; MAP-DAG: glue {{[0-9a-f]+}} 00000018 SysBeep InterfaceLib
; MAP-DAG: glue {{[0-9a-f]+}} 00000018 YieldToAnyThread ThreadsLib

;; "Joy!peffpwpc", version 1, three sections of which two are instantiated.
; HDR:      0000000 4a 6f 79 21 70 65 66 66 70 77 70 63 00 00 00 01
; HDR:      0000032 00 03 00 02

;; Code (kind 0, shared globally), unpacked data (kind 1, shared in the
;; process) and the loader section (kind 4).
; SEC:      0000056 {{.*}} 00 04 04 00 ff ff ff ff
; SEC:      0000088 {{.*}} 01 01 04 00 ff ff ff ff
; SEC:      0000120 04 04 04 00

;; A MacBinary II header: the name, the type and the creator.
; BIN:      0000000 00 05 48 65 6c 6c 6f 00
; BIN:      0000064 00 41 50 50 4c 54 45 53 54

target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

@table = global ptr @helper

declare i32 @helper(i32)
declare void @__imp_SysBeep(i16)
declare void @YieldToAnyThread()

define i32 @dead() {
  ret i32 3
}

define i32 @main() {
  call void @__imp_SysBeep(i16 1)
  call void @YieldToAnyThread()
  %f = load ptr, ptr @table
  %r = call i32 %f(i32 1)
  ret i32 %r
}
