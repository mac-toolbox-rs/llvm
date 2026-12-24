; REQUIRES: m68k
;; --segment-size cuts the code into segments in the data fork, which the
;; Mac SDK's segment68.c loads and frees. The image in CODE 1 has a jump table
;; (8 bytes for each function called from another segment, or whose address is
;; taken) and a table of the segments.

; RUN: rm -rf %t && split-file %s %t
; RUN: llc -mtriple=m68k-apple-macos -mcpu=M68020 -code-model=large -function-sections -data-sections -filetype=obj %t/a.ll -o %t/a.o
; RUN: llc -mtriple=m68k-apple-macos -mcpu=M68020 -code-model=large -function-sections -data-sections -filetype=obj %t/lib.ll -o %t/lib.o
; RUN: llvm-ar rcs %t/librt.a %t/lib.o
; RUN: code-ld --verbose %t/a.o -L%t -lrt -o %t/a.bin --map %t/a.map --segment-size 1 | FileCheck %s --check-prefix=INFO
; RUN: %python -c "import sys; d = open(sys.argv[1], 'rb').read(); n = int.from_bytes(d[83:87], 'big'); sys.stdout.buffer.write(d[128:128 + n])" %t/a.bin > %t/a.data
; RUN: od -A d -t x1 -N 24 %t/a.data | FileCheck %s --check-prefix=HEAD

;; main, two and three have 600 bytes each, so no two fit in 1 KB. Entries:
;; main (called by __start), two (called by main) and three (its address in
;; data). callee is called by three alone, in its segment.
; INFO: 3 segments, {{[0-9]+}} bytes; 3 entries

;; 'SEG8', the size of the code, one entry, no patches.
; HEAD: 53 45 47 38 00 00 {{[0-9a-f]+ [0-9a-f]+}} 00 00 00 01 00 00 00 00

;; A resident function stays in the image.
; RUN: code-ld --verbose %t/a.o -L%t -lrt -o %t/b.bin --segment-size 1 --resident 'tw*' | FileCheck %s --check-prefix=RESIDENT
; RESIDENT: 2 segments, {{[0-9]+}} bytes; 2 entries

;; The order of the functions.
; RUN: echo three > %t/order && echo main >> %t/order
; RUN: code-ld --verbose %t/a.o -L%t -lrt -o %t/c.bin --segment-size 2 --segment-order %t/order | FileCheck %s --check-prefix=ORDER
; ORDER: 1 segments,

;; Without the runtime there is nothing to load the segments with.
; RUN: not code-ld %t/a.o -o %t/d.bin --segment-size 1 2>&1 | FileCheck %s --check-prefix=NORT
; NORT: error: --segment-size needs the C library (its __mac_segment_fault)
; RUN: not code-ld %t/a.o -L%t -lrt -o %t/d.bin --segment-size 1 --code %t/x 2>&1 | FileCheck %s --check-prefix=CONFLICT
; CONFLICT: error: --segment-size does not go with

;; Code with a frame description stays in the image.
; RUN: FileCheck %s --check-prefix=MAP --input-file %t/a.map
; MAP-DAG: r unwinds
; MAP-DAG: r __mac_segment_fault

;--- a.ll
target triple = "m68k-apple-macos"
declare void @may_unwind()
@pointer = global ptr @three, align 2
define void @__start() nounwind {
  call void @main()
  ret void
}
define void @main() nounwind {
  call void asm sideeffect ".rept 300\0Anop\0A.endr", ""()
  call void @two()
  ret void
}
define void @two() nounwind {
  call void asm sideeffect ".rept 300\0Anop\0A.endr", ""()
  %f = load ptr, ptr @pointer
  call void %f()
  ret void
}
define void @three() nounwind {
  call void asm sideeffect ".rept 300\0Anop\0A.endr", ""()
  call void @callee()
  call void @unwinds()
  ret void
}
; Not nounwind: the unwinder needs its code in one place, so it is resident.
define void @unwinds() {
  call void @may_unwind()
  ret void
}
define internal void @callee() noinline nounwind {
  call void asm sideeffect "nop", ""()
  ret void
}

;--- lib.ll
target triple = "m68k-apple-macos"
@__mac_segment_config = global [5 x i32] [i32 1397049144, i32 0, i32 0, i32 0, i32 0], align 2
define void @may_unwind() {
  ret void
}
define void @__mac_segment_fault() nounwind {
  ret void
}
