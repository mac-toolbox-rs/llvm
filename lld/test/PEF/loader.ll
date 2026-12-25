; What the Code Fragment Manager reads: the libraries and their imports, the
; relocations and the main symbol.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llc -mtriple=powerpc-apple-macos9 -filetype=obj a.ll -o a.o
; RUN: pef-ld -o a.bin --pef a.pef --debug-file a.xcoff --imports imports.json a.o
; RUN: %python %S/Inputs/pefdump.py a.pef | FileCheck %s
; RUN: llvm-objdump -d --no-show-raw-insn a.xcoff | FileCheck %s --check-prefix=CODE

; CHECK:      section 0: kind 0 share 4 align 16
; CHECK-NEXT: section 1: kind 1 share 1 align 16
; CHECK-NEXT: section 2: kind 4 share 4 align 16
; CHECK-NEXT: main 1 init -1 term -1 exports 0

;; A library's name is in Mac OS Roman, where TRADE MARK SIGN is 0xaa. The
;; library that may be missing has the flag 0x40, and its symbols 0x80. A
;; function has the class 2 (a descriptor), data 1.
; CHECK-NEXT: library InterfaceLib flags 00
; CHECK-NEXT:   import SysBeep class 02
; CHECK-NEXT:   import qd class 01
; CHECK-NEXT: library QuickDraw\xaa 3D Accelerator flags 00
; CHECK-NEXT:   import QADeviceGetFirstEngine class 02
; CHECK-NEXT: library ThreadsLib flags 40
; CHECK-NEXT:   import YieldToAnyThread class 82

;; A pointer in a packed structure can be at any address.
; CHECK-DAG: word [[#%x,P:]]: code+{{[0-9a-f]+}}
; CHECK-DAG: word {{[0-9a-f]*[13579bdf]}}: import qd+0
; CHECK-DAG: import SysBeep+0
; CHECK-DAG: import QADeviceGetFirstEngine+0
; CHECK-DAG: import YieldToAnyThread+0
; CHECK:     main descriptor: code

;; A call to an import goes through glue, and r2 is restored after it.
; CODE-LABEL: <.main>:
; CODE:       bl {{.*}}<.SysBeep>
; CODE-NEXT:  lwz 2, 20(1)
; CODE:       bl {{.*}}<.QADeviceGetFirstEngine>
; CODE-NEXT:  lwz 2, 20(1)
; CODE-LABEL: <.SysBeep>:
; CODE-NEXT:  lwz 12, {{[0-9]+}}(2)
; CODE-NEXT:  stw 2, 20(1)
; CODE-NEXT:  lwz 0, 0(12)
; CODE-NEXT:  lwz 2, 4(12)
; CODE-NEXT:  mtctr 0
; CODE-NEXT:  bctr

;--- imports.json
{
  "InterfaceLib": {"func": ["SysBeep"], "data": ["qd"]},
  "QuickDraw™ 3D Accelerator": {"func": ["QADeviceGetFirstEngine"], "data": []},
  "ThreadsLib": {"func": ["YieldToAnyThread"], "data": [], "weak": true}
}

;--- a.ll
target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

@qd = external global i32
@packed = global <{ i8, ptr }> <{ i8 1, ptr @qd }>, align 1

declare void @__imp_SysBeep(i16)
declare i32 @__imp_QADeviceGetFirstEngine(i32)
declare void @YieldToAnyThread()

define i32 @main() {
  %q = load volatile i8, ptr @packed
  call void @__imp_SysBeep(i16 1)
  %r = call i32 @__imp_QADeviceGetFirstEngine(i32 0)
  call void @YieldToAnyThread()
  ret i32 %r
}
