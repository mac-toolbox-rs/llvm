;; A section whose name only begins with .fini_array (picolibc's
;; .fini_array_onexit: a pointer to the static function that runs the atexit
;; list) is the last part of the destructor table, as KEEP (*(.fini_array*))
;; after the sorted sections makes it in a GNU linker script: it follows
;; .fini_array.N and .fini_array, whatever the order of the objects,
;; __fini_array_end counts it, and it is kept (with what it points to)
;; although nothing refers to it. It is data, like the rest of the table,
;; although a const pointer makes it read-only. __libc_fini_array walks the
;; table backwards, so the atexit functions run before the destructors.

# RUN: rm -rf %t && split-file %s %t
# RUN: llc -filetype=obj -function-sections -data-sections %t/main.ll -o %t/main.o
# RUN: llc -filetype=obj -function-sections -data-sections %t/onexit.ll -o %t/onexit.o
# RUN: llc -filetype=obj -function-sections -data-sections %t/dtors.ll -o %t/dtors.o
# RUN: llvm-readelf -S %t/onexit.o | FileCheck %s --check-prefix=SEC
# RUN: code-ld -o %t/a.bin --map %t/a.map --debug-file %t/a.elf \
# RUN:   %t/main.o %t/onexit.o %t/dtors.o
# RUN: llvm-nm -n %t/a.elf > %t/a.nm
# RUN: llvm-objdump -s -j .data %t/a.elf > %t/a.data
# RUN: cat %t/a.map %t/a.nm %t/a.data | FileCheck %s --implicit-check-not=unused

;; The section is not writable.
# SEC: .fini_array_onexit PROGBITS {{[0-9a-f]+}} {{[0-9a-f]+}} 000004 00 A 0

;; The map: the code (run_exitprocs is kept), the read-only data, then the
;; table: .fini_array.101, .fini_array, and .fini_array_onexit last; the data
;; after it.
# CHECK-DAG:  [[#%.8x,EARLY:]] r fin_early
# CHECK-DAG:  [[#%.8x,DEFAULT:]] r fin_default
# CHECK-DAG:  [[#%.8x,EXIT:]] r run_exitprocs
# CHECK:      r ro
# CHECK:      r __eh_frame_end
# CHECK:      [[#%.8x,START:]] r __fini_array_start
# CHECK:      [[#%.8x,START]] r dtor_early
# CHECK-NEXT: [[#%.8x,START+4]] r dtor_default
# CHECK-NEXT: [[#%.8x,START+8]] r onexit
# CHECK-NEXT: [[#%.8x,START+12]] r __fini_array_end
# CHECK-NEXT: [[#%.8x,START+12]] r rw

;; In the debug file it is in .data (D), not in .rodata (R).
# CHECK:      R ro
# CHECK:      D dtor_early
# CHECK-NEXT: D dtor_default
# CHECK-NEXT: D onexit

;; The words of the table: fin_early, fin_default, run_exitprocs.
# CHECK:      Contents of section .data:
# CHECK-NEXT: {{[0-9a-f]+}} [[#%.8x,EARLY]] [[#%.8x,DEFAULT]] [[#%.8x,EXIT]] 00000006

;; Without it the table ends after .fini_array.
# RUN: code-ld -o %t/b.bin --map %t/b.map %t/main.o %t/dtors.o
# RUN: FileCheck %s --input-file %t/b.map --check-prefix=NONE
# NONE:      [[#%.8x,START:]] r dtor_early
# NONE-NEXT: [[#%.8x,START+4]] r dtor_default
# NONE-NEXT: [[#%.8x,START+8]] r __fini_array_end

#--- main.ll
target triple = "m68k-apple-macos"

@dtor_early = global ptr @fin_early, section ".fini_array.101"
@ro = constant i32 5
@rw = global i32 6

@__fini_array_start = external global [0 x ptr]
@__fini_array_end = external global [0 x ptr]

define void @__start() {
  %s = ptrtoint ptr @__fini_array_start to i32
  %e = ptrtoint ptr @__fini_array_end to i32
  %n = sub i32 %e, %s
  %v = load i32, ptr @ro
  %m = call i32 @main()
  %a = add i32 %n, %v
  %b = add i32 %a, %m
  store i32 %b, ptr @rw
  ret void
}

define i32 @main() {
  ret i32 0
}

define void @fin_early() {
  ret void
}

define void @unused() {
  ret void
}

#--- onexit.ll
target triple = "m68k-apple-macos"

;; As picolibc has it, but global, to be in the map.
@onexit = constant ptr @run_exitprocs, section ".fini_array_onexit"

define void @run_exitprocs() noinline {
  ret void
}

#--- dtors.ll
target triple = "m68k-apple-macos"

@dtor_default = global ptr @fin_default, section ".fini_array"

define void @fin_default() {
  ret void
}
