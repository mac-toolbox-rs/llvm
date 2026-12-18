; RUN: rm -rf %t && mkdir -p %t
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj -function-sections %s -o %t/a.o
; RUN: env SOURCE_DATE_EPOCH=0 pef-ld -o %t/a.bin --name T --debug-file %t/a.xcoff \
; RUN:   --imports %S/Inputs/imports.json %t/a.o
; RUN: env SOURCE_DATE_EPOCH=0 pef-ld -o %t/b.bin --name T \
; RUN:   --imports %S/Inputs/imports.json %t/a.o
;; The program is the same with and without the debug file.
; RUN: cmp %t/a.bin %t/b.bin
; RUN: llvm-objdump -h %t/a.xcoff | FileCheck %s --check-prefix=SEC
; RUN: llvm-nm %t/a.xcoff | FileCheck %s --check-prefix=SYM \
; RUN:   --implicit-check-not=dead
; RUN: llvm-objdump -s -j .dwrnges %t/a.xcoff | FileCheck %s --check-prefix=RANGES

;; The two PEF sections at AIX's addresses, the zeroed data after the
;; initialized data, and the DWARF sections.
; SEC: file format aixcoff-rs6000
; SEC: .text {{[0-9a-f]+}} 10000000 TEXT
; SEC: .data {{[0-9a-f]+}} 20000000 DATA
; SEC: .bss  {{[0-9a-f]+}} 2000{{[0-9a-f]+}} BSS
; SEC-DAG: .dwinfo {{[0-9a-f]+}} 00000000 DEBUG
; SEC-DAG: .dwline {{[0-9a-f]+}} 00000000 DEBUG
; SEC-DAG: .dwabrev {{[0-9a-f]+}} 00000000 DEBUG

;; A symbol for the code and for the descriptor of each function that is
;; kept, for the glue of the import, and one TOC anchor.
; SYM-DAG: 10000000 T .main
; SYM-DAG: 100000{{[0-9a-f]+}} t .SysBeep
; SYM-DAG: 200000{{[0-9a-f]+}} D main
; SYM-DAG: 200000{{[0-9a-f]+}} D counter
; SYM-DAG: 200000{{[0-9a-f]+}} d TOC

;; The address ranges of the unit: the functions that are kept at their
;; addresses in the debug file, and 1 for the start and the end of the one
;; that was removed (a pair of zeros would end the list).
; RANGES-DAG: 100000
; RANGES-DAG: 00000001 00000001

target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

@counter = global i32 7

declare void @__imp_SysBeep(i16)

define i32 @dead() !dbg !9 {
  ret i32 3, !dbg !10
}

define i32 @main() !dbg !5 {
  call void @__imp_SysBeep(i16 1), !dbg !8
  %v = load i32, ptr @counter, !dbg !8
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
!9 = distinct !DISubprogram(name: "dead", scope: !1, file: !1, line: 9, type: !4, scopeLine: 9, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!10 = !DILocation(line: 10, column: 3, scope: !9)
