; RUN: llc < %s -mtriple=m68k -mcpu=M68000 | FileCheck %s --check-prefix=M68000
; RUN: llc < %s -mtriple=m68k -mcpu=M68020 | FileCheck %s --check-prefix=M68020
; RUN: llc < %s -mtriple=m68k -mcpu=M68000 -filetype=obj \
; RUN:   | llvm-objdump -d --no-show-raw-insn - | FileCheck %s --check-prefix=OBJ

; link.w takes a frame of up to 32 KB. A larger frame was given to link.w
; anyway, which silently kept the low 16 bits of its size: link.w %a6,#-40008
; became #25528. The 68020 and later take link.l, and the 68000 and 68010
; link.w with no frame and then a stack adjustment.

declare void @use(ptr)
declare i32 @get()

define void @small() nounwind "frame-pointer"="all" {
; M68000-LABEL: small:
; M68000:       link.w %a6, #-32608
; M68020-LABEL: small:
; M68020:       link.w %a6, #-32608
  %a = alloca [32600 x i8]
  call void @use(ptr %a)
  ret void
}

define void @large() nounwind "frame-pointer"="all" {
; M68000-LABEL: large:
; M68000:       link.w %a6, #0
; M68000-NEXT:  suba.l #70008, %sp
; M68020-LABEL: large:
; M68020:       link.l %a6, #-70008
; OBJ-LABEL:    <large>:
; OBJ-NEXT:     link.w %a6, #0
; OBJ-NEXT:     suba.l #70008, %sp
  %a = alloca [70000 x i8]
  call void @use(ptr %a)
  ret void
}

; The callee-saved registers are saved below the whole frame.
define i32 @large_csr() nounwind "frame-pointer"="all" {
; M68000-LABEL: large_csr:
; M68000:       link.w %a6, #0
; M68000-NEXT:  suba.l #40016, %sp
; M68000-NEXT:  movem.l %d2, (-4,%a6)
; M68020-LABEL: large_csr:
; M68020:       link.l %a6, #-40016
; M68020-NEXT:  movem.l %d2, (-4,%a6)
  %a = alloca [40000 x i8]
  %x = call i32 @get()
  %y = call i32 @get()
  call void @use(ptr %a)
  %s = add i32 %x, %y
  ret i32 %s
}
