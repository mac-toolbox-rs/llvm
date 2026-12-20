; RUN: llc < %s -mtriple=m68k -mcpu=M68000 -verify-machineinstrs | FileCheck %s
; RUN: llc < %s -mtriple=m68k -mcpu=M68020 -verify-machineinstrs | FileCheck %s
; RUN: llc < %s -mtriple=m68k -mcpu=M68000 -filetype=obj \
; RUN:   | llvm-objdump -d --no-show-raw-insn - | FileCheck %s --check-prefix=OBJ

; In a frame of more than 32 KB, an offset from the frame or stack pointer
; that does not fit the 16-bit displacement of (d16,An) was written to it
; anyway, which silently kept its low bits: lea (-40000,%a6) became
; (25536,%a6), and the argument load (40008,%sp) became (-25528,%sp). The
; address is now formed in a register (the destination of an lea, or one the
; register scavenger finds) with movea and adda, which leave the condition
; codes alone.

declare void @use(ptr)

define void @fp_local() nounwind "frame-pointer"="all" {
; CHECK-LABEL: fp_local:
; CHECK:       move.l %a6, %a0
; CHECK-NEXT:  adda.l #-40004, %a0
; CHECK-NEXT:  move.l %a0, (%sp)
; OBJ-LABEL:   <fp_local>:
; OBJ:         move.l %a6, %a0
; OBJ-NEXT:    adda.l #4294927292, %a0
  %a = alloca [40000 x i8]
  call void @use(ptr %a)
  ret void
}

define i32 @sp_args(i32 %a, i32 %b) nounwind {
; CHECK-LABEL: sp_args:
; CHECK:       suba.l #40012, %sp
; CHECK:       jsr use
; CHECK-NEXT:  move.l %sp, %a0
; CHECK-NEXT:  adda.l #40016, %a0
; CHECK-NEXT:  move.l (0,%a0), %d0
; CHECK-NEXT:  move.l %sp, %a0
; CHECK-NEXT:  adda.l #40020, %a0
; CHECK-NEXT:  add.l (0,%a0), %d0
; CHECK-NEXT:  adda.l #40012, %sp
  %buf = alloca [40000 x i8]
  call void @use(ptr %buf)
  %s = add i32 %a, %b
  ret i32 %s
}

; With every address register in use, the scavenger frees one through the
; emergency slot that a large frame gets, near the stack pointer.
define i32 @pressure(ptr %p0, ptr %p1, ptr %p2, ptr %p3, ptr %p4, ptr %p5,
                     i32 %i) nounwind {
; CHECK-LABEL: pressure:
; CHECK:       movem.l %a6, ([[SLOT:[0-9]+]],%sp)
; CHECK:       move.l %sp, %a6
; CHECK-NEXT:  adda.l #{{[0-9]+}}, %a6
; CHECK-NEXT:  move.l (0,%a6), %d0
; CHECK-NEXT:  movem.l ([[SLOT]],%sp), %a6
  %buf = alloca [40000 x i8]
  %small = alloca i32
  call void @use(ptr %buf)
  call void @use(ptr %small)
  %q0 = load volatile ptr, ptr %p0
  %q1 = load volatile ptr, ptr %p1
  %q2 = load volatile ptr, ptr %p2
  %q3 = load volatile ptr, ptr %p3
  %q4 = load volatile ptr, ptr %p4
  %q5 = load volatile ptr, ptr %p5
  %v = load volatile i32, ptr %small
  store volatile i32 %v, ptr %q0
  store volatile i32 %v, ptr %q1
  store volatile i32 %v, ptr %q2
  store volatile i32 %v, ptr %q3
  store volatile i32 %v, ptr %q4
  store volatile i32 %v, ptr %q5
  store volatile i32 %i, ptr %small
  %w = load volatile i32, ptr %q0
  %x = load volatile i32, ptr %q1
  %y = load volatile i32, ptr %q2
  %z = load volatile i32, ptr %q3
  %u = load volatile i32, ptr %q4
  %t = load volatile i32, ptr %q5
  %s1 = add i32 %w, %x
  %s2 = add i32 %s1, %y
  %s3 = add i32 %s2, %z
  %s4 = add i32 %s3, %u
  %s5 = add i32 %s4, %t
  ret i32 %s5
}

; An argument above 32 KB of incoming arguments.
%big = type { [40000 x i8] }
define i32 @big_args(ptr byval(%big) %s, i32 %x) nounwind {
; CHECK-LABEL: big_args:
; CHECK:       move.l %sp, %a0
; CHECK-NEXT:  adda.l #40008, %a0
; CHECK-NEXT:  move.l (0,%a0), %d0
  ret i32 %x
}
