; Vector operations that Rust's std::simd is made of, on a processor with the
; first AltiVec (no VSX): the ones that were done lane by lane, or not at all.

; RUN: llc -mtriple=powerpc-apple-macos9.2 -verify-machineinstrs < %s | FileCheck %s

; A NaN gives way to the other operand, which vmaxfp does not do itself. This
; crashed: SELECT_CC was promoted to integers with the operands it compares.
; CHECK-LABEL: .maximumnum:
; CHECK-DAG:     vcmpeqfp [[A:[0-9]+]], 2, 2
; CHECK-DAG:     vcmpeqfp [[B:[0-9]+]], 3, 3
; CHECK-DAG:     vsel [[L:[0-9]+]], 3, 2, [[A]]
; CHECK-DAG:     vsel [[R:[0-9]+]], 2, 3, [[B]]
; CHECK:         vmaxfp 2, [[L]], [[R]]
define <4 x float> @maximumnum(<4 x float> %a, <4 x float> %b) #0 {
  %r = call nsz <4 x float> @llvm.maximumnum.v4f32(<4 x float> %a, <4 x float> %b)
  ret <4 x float> %r
}

; CHECK-LABEL: .minimumnum_nnan:
; CHECK-NOT:     vsel
; CHECK:         vminfp 2, 2, 3
define <4 x float> @minimumnum_nnan(<4 x float> %a, <4 x float> %b) #0 {
  %r = call nnan <4 x float> @llvm.minimumnum.v4f32(<4 x float> %a, <4 x float> %b)
  ret <4 x float> %r
}

; CHECK-LABEL: .maximum:
; CHECK-NOT:     vsel
; CHECK:         vmaxfp 2, 2, 3
define <4 x float> @maximum(<4 x float> %a, <4 x float> %b) #0 {
  %r = call <4 x float> @llvm.maximum.v4f32(<4 x float> %a, <4 x float> %b)
  ret <4 x float> %r
}

; CHECK-LABEL: .to_signed:
; CHECK:         vctsxs 2, 2, 0
define <4 x i32> @to_signed(<4 x float> %a) #0 {
  %r = call <4 x i32> @llvm.fptosi.sat.v4i32.v4f32(<4 x float> %a)
  ret <4 x i32> %r
}

; CHECK-LABEL: .to_unsigned:
; CHECK:         vctuxs 2, 2, 0
define <4 x i32> @to_unsigned(<4 x float> %a) #0 {
  %r = call <4 x i32> @llvm.fptoui.sat.v4i32.v4f32(<4 x float> %a)
  ret <4 x i32> %r
}

; Saturating to 16 bits is something else.
; CHECK-LABEL: .to_short:
; CHECK:         blr
define <4 x i16> @to_short(<4 x float> %a) #0 {
  %r = call <4 x i16> @llvm.fptosi.sat.v4i16.v4f32(<4 x float> %a)
  ret <4 x i16> %r
}

; CHECK-LABEL: .rint:
; CHECK:         vrfin 2, 2
define <4 x float> @rint(<4 x float> %a) #0 {
  %r = call <4 x float> @llvm.rint.v4f32(<4 x float> %a)
  ret <4 x float> %r
}

; CHECK-LABEL: .roundeven:
; CHECK:         vrfin 2, 2
define <4 x float> @roundeven(<4 x float> %a) #0 {
  %r = call <4 x float> @llvm.roundeven.v4f32(<4 x float> %a)
  ret <4 x float> %r
}

; CHECK-LABEL: .round:
; CHECK-NOT:     bl
; CHECK:         vrfiz
; CHECK:         vcmpgefp
; CHECK:         vsel
define <4 x float> @round(<4 x float> %a) #0 {
  %r = call <4 x float> @llvm.round.v4f32(<4 x float> %a)
  ret <4 x float> %r
}

; "Any" and "all" are one comparison with zero, and a branch on CR6: its LT bit
; (24) says that no lane is set, and its EQ bit (26) that all are.
; CHECK-LABEL: .branch_any:
; CHECK:         vcmpequb. {{[0-9]+}}, {{[0-9]+}}, {{[0-9]+}}
; CHECK-NOT:     mfcr
; CHECK:         {{bge|blt}} 6,
define void @branch_any(<16 x i8> %a, <16 x i8> %b) #0 {
  %c = icmp eq <16 x i8> %a, %b
  %m = bitcast <16 x i1> %c to i16
  %any = icmp ne i16 %m, 0
  br i1 %any, label %yes, label %no
yes:
  call void @f()
  br label %no
no:
  ret void
}

; CHECK-LABEL: .branch_all:
; CHECK:         vcmpequb. {{[0-9]+}}, {{[0-9]+}}, {{[0-9]+}}
; CHECK-NOT:     mfcr
; CHECK:         {{bne|beq}} 6,
define void @branch_all(<4 x float> %a, <4 x float> %b) #0 {
  %c = fcmp oeq <4 x float> %a, %b
  %m = bitcast <4 x i1> %c to i4
  %all = icmp eq i4 %m, -1
  br i1 %all, label %yes, label %no
yes:
  call void @f()
  br label %no
no:
  ret void
}

; The mask as a number, the first lane lowest (as std::simd wants it).
; CHECK-LABEL: .bits:
; CHECK:         vsum4shs
; CHECK:         vsumsws
; CHECK:         stvx
; CHECK-NOT:     rlwimi
; CHECK:         {{lhz|lwz}} 3,
; CHECK-NOT:     rlwimi
; CHECK:         blr
define i16 @bits(<16 x i8> %a, <16 x i8> %b) #0 {
  %c = icmp eq <16 x i8> %a, %b
  %m = bitcast <16 x i1> %c to i16
  %r = call i16 @llvm.bitreverse.i16(i16 %m)
  ret i16 %r
}

; The first lane highest.
; CHECK-LABEL: .bits_from_top:
; CHECK:         vsum4shs
; CHECK:         vsumsws
; CHECK:         blr
define i8 @bits_from_top(<8 x i16> %a, <8 x i16> %b) #0 {
  %c = icmp eq <8 x i16> %a, %b
  %m = bitcast <8 x i1> %c to i8
  ret i8 %m
}

declare void @f()

attributes #0 = { nounwind "target-features"="+altivec" }
