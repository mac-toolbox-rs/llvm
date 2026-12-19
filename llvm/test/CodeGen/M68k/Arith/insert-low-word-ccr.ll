; RUN: llc < %s -mtriple=m68k-apple-macos -O0 -verify-machineinstrs | FileCheck %s

; The low-word half of an INSERT_SUBREG ((shl x, 16) is SWAP, then CLR.W of
; the low word) is a word copy into a register whose high word is live. When
; the condition codes are live across that copy (here the X bit, between the
; ADD.L and ADDX.L of a 64-bit add), code for the 68000 makes the copy through
; the stack with MOVEM, which leaves them alone. It used to copy the whole
; source register and so replace the destination's high word: at -O0 the
; product of a 32-bit multiply by a constant lost its high word.

; CHECK-LABEL: f:
; CHECK:      swap %d[[HI:[0-7]]]
; CHECK:      move.w %d[[HI]], %d[[LOW:[0-7]]]
; CHECK-NEXT: clr.w %d[[LOW]]
; CHECK:      add.l
; CHECK:      lea (-4,%sp), %sp
; CHECK-NEXT: movem.l %d[[HI]], (0,%sp)
; CHECK-NEXT: movem.w %d[[LOW]], (2,%sp)
; CHECK-NEXT: movem.l (0,%sp), %d[[HI]]
; CHECK-NEXT: lea (4,%sp), %sp
; CHECK-NEXT: addx.l

declare void @use(i32)

define void @f(ptr %out, i32 %s, ptr %q) nounwind {
  %m = mul i32 %s, 19
  %n = mul i32 %s, 26
  call void @use(i32 %s)
  %x = load i128, ptr %q
  %lo = trunc i128 %x to i64
  %h = lshr i128 %x, 64
  %hi = trunc i128 %h to i64
  %e = xor i64 %lo, %hi
  %a = add i64 %e, %hi
  store i64 %a, ptr %out
  %p1 = getelementptr i32, ptr %out, i32 2
  store i32 %m, ptr %p1
  %p2 = getelementptr i32, ptr %out, i32 3
  store i32 %n, ptr %p2
  ret void
}
