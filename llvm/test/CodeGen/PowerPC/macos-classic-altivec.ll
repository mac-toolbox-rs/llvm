; AltiVec on classic Mac OS, where another compiler of the time went wrong:
; loads at large offsets, vector zeros, and vectors far from the stack pointer.

; RUN: llc -mtriple=powerpc-apple-macos9.2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=powerpc-apple-macos9.2 -verify-machineinstrs -O0 < %s \
; RUN:   | FileCheck %s --check-prefix=O0

declare void @use(ptr, ptr)

; lvx has no immediate offset: 3584 and 77824 (1 * 65536 + 12288) go through a
; register.
; CHECK-LABEL: .offsets:
; CHECK-DAG:     li [[A:[0-9]+]], 3584
; CHECK-DAG:     lvx {{[0-9]+}}, 3, [[A]]
; CHECK-DAG:     lis [[B:[0-9]+]], 1
; CHECK-DAG:     ori [[C:[0-9]+]], [[B]], 12288
; CHECK-DAG:     lvx {{[0-9]+}}, 3, [[C]]
; CHECK:         blr
define <4 x i32> @offsets(ptr %p) #0 {
  %q = getelementptr i8, ptr %p, i32 3584
  %r = getelementptr i8, ptr %p, i32 77824
  %a = load <4 x i32>, ptr %q, align 16
  %b = load <4 x i32>, ptr %r, align 16
  %c = add <4 x i32> %a, %b
  ret <4 x i32> %c
}

; CHECK-LABEL: .zero:
; CHECK:         vxor 2, 2, 2
; O0-LABEL: .zero:
; O0:            vxor 2, 2, 2
define <4 x float> @zero() #0 {
  ret <4 x float> zeroinitializer
}

; A vector beyond a 40000-byte array: its address does not fit in 16 bits.
; CHECK-LABEL: .far_local:
; CHECK:         lis [[H:[0-9]+]], 0
; CHECK:         ori [[L:[0-9]+]], [[H]], 40064
; CHECK:         add [[V:[0-9]+]], 1, [[L]]
; CHECK:         stvx 2, 0, [[V]]
; CHECK:         bl .use[PR]
; CHECK:         lvx 2, 0, [[V]]
; CHECK:         blr
; O0-LABEL: .far_local:
; O0:            ori {{[0-9]+}}, {{[0-9]+}}, 40080
; O0:            stvx 2, 0,
; O0:            bl .use[PR]
; O0:            lvx 2, 0,
define <4 x float> @far_local(<4 x float> %a) #0 {
  %v = alloca <4 x float>, align 16
  %big = alloca [40000 x i8], align 16
  store <4 x float> %a, ptr %v, align 16
  call void @use(ptr %big, ptr %v)
  %b = load <4 x float>, ptr %v, align 16
  ret <4 x float> %b
}

attributes #0 = { nounwind "target-features"="+altivec" }
