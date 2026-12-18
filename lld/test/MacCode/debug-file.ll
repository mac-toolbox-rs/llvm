; RUN: rm -rf %t && mkdir -p %t
; RUN: llc -mtriple=m68k-apple-macos -filetype=obj -function-sections \
; RUN:   -data-sections %s -o %t/a.o
; RUN: env SOURCE_DATE_EPOCH=0 code-ld -o %t/a.bin --name T --debug-file %t/a.elf %t/a.o
; RUN: env SOURCE_DATE_EPOCH=0 code-ld -o %t/b.bin --name T %t/a.o
;; The program is the same with and without the debug file.
; RUN: cmp %t/a.bin %t/b.bin
; RUN: llvm-objdump -h %t/a.elf | FileCheck %s --check-prefix=SEC
; RUN: llvm-objdump -p %t/a.elf | FileCheck %s --check-prefix=PHDR
; RUN: llvm-nm %t/a.elf | FileCheck %s --check-prefix=SYM \
; RUN:   --implicit-check-not=unused
; RUN: llvm-objdump -s -j .debug_ranges %t/a.elf | FileCheck %s --check-prefix=RANGES

;; The image in four sections, one after another from the debug file's base
;; address, and the DWARF sections.
; SEC: file format elf32-m68k
; SEC: .text   {{[0-9a-f]+}} 10000000 TEXT
; SEC: .rodata {{[0-9a-f]+}} 100000{{[0-9a-f]+}} DATA
; SEC: .data   {{[0-9a-f]+}} 100000{{[0-9a-f]+}} DATA
; SEC: .bss    {{[0-9a-f]+}} 100000{{[0-9a-f]+}} BSS
; SEC-DAG: .debug_info {{[0-9a-f]+}} 00000000 DEBUG
; SEC-DAG: .debug_line {{[0-9a-f]+}} 00000000 DEBUG
; SEC-DAG: .debug_abbrev {{[0-9a-f]+}} 00000000 DEBUG

;; One segment: the image.
; PHDR: LOAD off 0x00000054 vaddr 0x10000000 paddr 0x10000000
; PHDR-NEXT: filesz 0x000000{{[0-9a-f]+}} memsz 0x000000{{[0-9a-f]+}} flags rwx

;; The names, the linker's own included; the local function too.
; SYM-DAG: 10000000 T __start
; SYM-DAG: 100000{{[0-9a-f]+}} T main
; SYM-DAG: 100000{{[0-9a-f]+}} t helper
; SYM-DAG: 100000{{[0-9a-f]+}} D pointer
; SYM-DAG: {{[0-9a-f]+}} A __reloc_table

;; The address ranges of the unit: the functions that are kept at their
;; addresses in the debug file, and 1 for the start and the end of the one
;; that was removed (a pair of zeros would end the list).
; RANGES-DAG: 100000
; RANGES-DAG: 00000001 00000001

target datalayout = "E-m:e-p:32:16:32-i8:8:8-i16:16:16-i32:16:32-n8:16:32-a:0:16-S16"
target triple = "m68k-apple-macos"

@pointer = global ptr @main

define void @__start() {
  %f = load ptr, ptr @pointer
  %v = call i32 %f()
  ret void
}

define internal i32 @helper() noinline !dbg !11 {
  ret i32 5, !dbg !12
}

define i32 @unused() !dbg !9 {
  ret i32 3, !dbg !10
}

define i32 @main() !dbg !5 {
  %v = call i32 @helper(), !dbg !8
  ret i32 %v, !dbg !8
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}

!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "test", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "/src")
!2 = !{i32 2, !"Dwarf Version", i32 4}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !DISubroutineType(types: !{})
!5 = distinct !DISubprogram(name: "main", scope: !1, file: !1, line: 3, type: !4, scopeLine: 3, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!8 = !DILocation(line: 4, column: 3, scope: !5)
!9 = distinct !DISubprogram(name: "unused", scope: !1, file: !1, line: 9, type: !4, scopeLine: 9, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!10 = !DILocation(line: 10, column: 3, scope: !9)
!11 = distinct !DISubprogram(name: "helper", scope: !1, file: !1, line: 12, type: !4, scopeLine: 12, spFlags: DISPFlagLocalToUnit | DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!12 = !DILocation(line: 13, column: 3, scope: !11)
