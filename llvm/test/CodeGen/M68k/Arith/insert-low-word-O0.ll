; RUN: llc < %s -mtriple=m68k-apple-macos -O0 -verify-machineinstrs | FileCheck %s
; RUN: llc < %s -mtriple=m68k-apple-macos -O2 -verify-machineinstrs | FileCheck %s

; On the 68000 a 32-bit multiply by a constant is made of 16-bit MULU, and
; (shl x, 16) of SWAP and CLR.W, which replaces only the low word
; (INSERT_SUBREG). A word written to an address register (move.w to An,
; movea.w) is sign-extended to 32 bits, so a value whose low word is written
; on its own must stay in a data register. At -O0 the fast register
; allocator used to give such a value an address register and lose its high
; word.

; CHECK-LABEL: mul_consts:
; CHECK-NOT: move.w %d{{[0-7]}}, %a{{[0-7]}}
; CHECK: rts
define void @mul_consts(ptr %out, i32 %seed) nounwind {
  %m0 = mul i32 %seed, 5
  %m1 = mul i32 %seed, 12
  %m2 = mul i32 %seed, 19
  %m3 = mul i32 %seed, 26
  %m4 = mul i32 %seed, 33
  %m5 = mul i32 %seed, 40
  %m6 = mul i32 %seed, 47
  %m7 = mul i32 %seed, 54
  %m8 = mul i32 %seed, 61
  %m9 = mul i32 %seed, 68
  store i32 %m0, ptr %out
  %p1 = getelementptr i32, ptr %out, i32 1
  store i32 %m1, ptr %p1
  %p2 = getelementptr i32, ptr %out, i32 2
  store i32 %m2, ptr %p2
  %p3 = getelementptr i32, ptr %out, i32 3
  store i32 %m3, ptr %p3
  %p4 = getelementptr i32, ptr %out, i32 4
  store i32 %m4, ptr %p4
  %p5 = getelementptr i32, ptr %out, i32 5
  store i32 %m5, ptr %p5
  %p6 = getelementptr i32, ptr %out, i32 6
  store i32 %m6, ptr %p6
  %p7 = getelementptr i32, ptr %out, i32 7
  store i32 %m7, ptr %p7
  %p8 = getelementptr i32, ptr %out, i32 8
  store i32 %m8, ptr %p8
  %p9 = getelementptr i32, ptr %out, i32 9
  store i32 %m9, ptr %p9
  ret void
}

; The same through (shl x, 16): the result keeps its high word.
; CHECK-LABEL: shl16_many:
; CHECK-NOT: move.w %d{{[0-7]}}, %a{{[0-7]}}
; CHECK: rts
define void @shl16_many(ptr %out, i32 %a, i32 %b, i32 %c, i32 %d) nounwind {
  %sa = shl i32 %a, 16
  %sb = shl i32 %b, 16
  %sc = shl i32 %c, 16
  %sd = shl i32 %d, 16
  %ra = or i32 %sa, %b
  %rb = or i32 %sb, %c
  %rc = or i32 %sc, %d
  %rd = or i32 %sd, %a
  store i32 %ra, ptr %out
  %p1 = getelementptr i32, ptr %out, i32 1
  store i32 %rb, ptr %p1
  %p2 = getelementptr i32, ptr %out, i32 2
  store i32 %rc, ptr %p2
  %p3 = getelementptr i32, ptr %out, i32 3
  store i32 %rd, ptr %p3
  ret void
}

; The low word of a pointer is still read directly (truncation).
; CHECK-LABEL: ptr_low_word:
; CHECK: rts
define i16 @ptr_low_word(ptr %p) nounwind {
  %i = ptrtoint ptr %p to i32
  %t = trunc i32 %i to i16
  ret i16 %t
}
