; Mac OS 9 keeps the AltiVec registers of a preemptive task only when their bits
; are set in VRSAVE (SPR 256), v0's being the most significant one. A function
; that uses them sets the bits and puts the caller's value back.

; RUN: llc -mtriple=powerpc-apple-macos9.2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=powerpc-apple-macos9.2 -verify-machineinstrs -O0 < %s \
; RUN:   | FileCheck %s --check-prefix=O0
; RUN: llc -mtriple=powerpc-apple-macos9.2 -mcpu=g4 -mattr=-altivec -filetype=obj -o /dev/null < %s
; RUN: llc -mtriple=powerpc-ibm-aix -mcpu=pwr4 < %s \
; RUN:   | FileCheck %s --check-prefix=AIX

; AIX-NOT: {{m[tf]vrsave|m[tf]spr}}

declare void @ext()
declare <4 x i32> @vext(<4 x i32>)

; v2 and v3: 0x30000000.
; CHECK-LABEL: .leaf:
; CHECK:         mfvrsave [[OLD:[0-9]+]]
; CHECK-NEXT:    oris [[NEW:[0-9]+]], [[OLD]], 12288
; CHECK-NEXT:    mtvrsave [[NEW]]
; CHECK-NEXT:    vadduwm 2, 2, 3
; CHECK-NEXT:    mtvrsave [[OLD]]
; CHECK-NEXT:    blr
; O0-LABEL: .leaf:
; O0:         mfvrsave {{[0-9]+}}
; O0:         mtvrsave
; O0:         vadduwm
; O0:         mtvrsave
; O0-NEXT:    {{addi 1, 1|blr}}
define <4 x i32> @leaf(<4 x i32> %a, <4 x i32> %b) #0 {
  %c = add <4 x i32> %a, %b
  ret <4 x i32> %c
}

; The feature alone changes nothing.
; CHECK-LABEL: .scalar:
; CHECK-NOT:     vrsave
; CHECK:         blr
define i32 @scalar(i32 %a) #0 {
  %b = add i32 %a, 1
  ret i32 %b
}

; A call to a function without vectors does not make its caller mark all the
; registers that a call may change.
; CHECK-LABEL: .calls_scalar:
; CHECK-NOT:     vrsave
; CHECK:         bl .ext[PR]
; CHECK-NOT:     vrsave
; CHECK:         blr
define void @calls_scalar() #0 {
  call void @ext()
  ret void
}

; Both values live across the call, which may switch to another cooperative
; thread and come back with that one's VRSAVE. The argument and the result of the
; call are this function's to mark.
; CHECK-LABEL: .calls_vector:
; CHECK:         mfvrsave [[OLD:[0-9]+]]
; CHECK:         oris [[NEW:[0-9]+]], [[OLD]], 8192
; CHECK-NEXT:    mtvrsave [[NEW]]
; CHECK:         lvx 2,
; CHECK:         bl .vext[PR]
; CHECK-NEXT:    nop
; CHECK-NEXT:    mtvrsave [[NEW]]
; CHECK:         stvx 2,
; CHECK:         mtvrsave [[OLD]]
; CHECK:         blr
define void @calls_vector(ptr %p) #0 {
  %a = load <4 x i32>, ptr %p, align 16
  %b = call <4 x i32> @vext(<4 x i32> %a)
  store <4 x i32> %b, ptr %p, align 16
  ret void
}

; Each way out puts it back, after the last vector instruction.
; CHECK-LABEL: .two_exits:
; CHECK:         mfvrsave [[OLD:[0-9]+]]
; CHECK:         mtvrsave
; CHECK:         vadduwm
; CHECK-NEXT:    stvx
; CHECK:         mtvrsave [[OLD]]
; CHECK-NEXT:    blr
; CHECK:         vxor
; CHECK:         stvx
; CHECK:         stvx
; CHECK:         mtvrsave [[OLD]]
; CHECK-NEXT:    blr
; CHECK-NOT:     mtvrsave
; CHECK:       .copy:
define i32 @two_exits(i32 %n, ptr %p, ptr %q) #0 {
entry:
  %z = icmp eq i32 %n, 0
  br i1 %z, label %none, label %some
none:
  tail call void @llvm.memset.p0.i32(ptr align 16 %p, i8 0, i32 32, i1 false)
  ret i32 7
some:
  %a = load <4 x i32>, ptr %p, align 16
  %b = add <4 x i32> %a, %a
  store <4 x i32> %b, ptr %q, align 16
  %r = load i32, ptr %q, align 16
  ret i32 %r
}

; A block copy that the compiler makes from vector loads and stores counts too.
; CHECK:         mtvrsave
; CHECK:         lvx
; CHECK:         stvx
; CHECK:         mtvrsave
; CHECK-NEXT:    blr
define void @copy(ptr %p, ptr %q) #0 {
  call void @llvm.memcpy.p0.p0.i32(ptr align 16 %p, ptr align 16 %q, i32 64, i1 false)
  ret void
}

; Registers that only inline assembly names: v0 and v31, 0x80000001.
; CHECK-LABEL: .assembly:
; CHECK:         mfvrsave [[OLD:[0-9]+]]
; CHECK-NEXT:    oris [[NEW:[0-9]+]], [[OLD]], 32768
; CHECK-NEXT:    ori [[NEW]], [[NEW]], 1
; CHECK-NEXT:    mtvrsave [[NEW]]
; CHECK:         vxor 31, 0, 0
; CHECK:         mtvrsave [[OLD]]
define void @assembly() #0 {
  call void asm sideeffect "vxor 0, 0, 0; vxor 31, 0, 0", "~{v0},~{v31}"()
  ret void
}

; What lives across a call is reloaded after VRSAVE is set.
; CHECK-LABEL: .reloads:
; CHECK:         bl .ext[PR]
; CHECK-NEXT:    nop
; CHECK-NEXT:    mtvrsave
; CHECK:         lvx
; O0-LABEL: .reloads:
; O0:         bl .ext[PR]
; O0-NOT:     {{lvx|lxvw4x}}
; O0:         mtvrsave
define <4 x i32> @reloads(ptr %p, ptr %q) #0 {
  %a = load <4 x i32>, ptr %p, align 16
  %b = load <4 x i32>, ptr %q, align 16
  call void @ext()
  %c = add <4 x i32> %a, %b
  %d = xor <4 x i32> %c, %a
  ret <4 x i32> %d
}

; The landing pad sets it as well.
; CHECK-LABEL: .catches:
; CHECK:         mfvrsave [[OLD:[0-9]+]]
; CHECK:         mtvrsave [[NEW:[0-9]+]]
; CHECK:         bl .ext[PR]
; CHECK-NEXT:    nop
; CHECK-NEXT:    mtvrsave [[NEW]]
; CHECK:         mtvrsave [[OLD]]
; CHECK:         blr
; CHECK:         mtvrsave [[NEW]]
define void @catches(ptr %p) #0 personality ptr @__gxx_personality_v0 {
  %a = load <4 x i32>, ptr %p, align 16
  %b = add <4 x i32> %a, %a
  store <4 x i32> %b, ptr %p, align 16
  invoke void @ext() to label %done unwind label %pad
done:
  ret void
pad:
  %l = landingpad { ptr, i32 } catch ptr null
  %c = load <4 x i32>, ptr %p, align 16
  %d = add <4 x i32> %c, %c
  store <4 x i32> %d, ptr %p, align 16
  ret void
}

declare i32 @__gxx_personality_v0(...)
declare void @llvm.memcpy.p0.p0.i32(ptr, ptr, i32, i1)
declare void @llvm.memset.p0.i32(ptr, i8, i32, i1)

attributes #0 = { "target-features"="+altivec" }
