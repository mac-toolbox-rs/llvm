; RUN: llc -mtriple=m68k -mcpu=M68000 -verify-machineinstrs < %s | FileCheck %s

; In a function with objects of variable size, the arguments of a call are
; allocated just before it. The stack pointer must be neither saved nor restored
; between that and the call. The calls here to divide are not in the IR, and
; nothing chains them to the instructions around them.

@a = external global i32

declare ptr @llvm.stacksave()
declare void @llvm.stackrestore(ptr)
declare void @use(ptr)

; The stack was restored after the arguments were stored, so that __umodsi3 read
; them from the wrong place.
define i32 @restore(i32 %n, i32 %d) nounwind {
; CHECK-LABEL: restore:
; CHECK:         move.l %sp, [[SAVED:%d[0-9]]]
; CHECK:         jsr use
; CHECK-NEXT:    adda.l #8, %sp
; CHECK-NEXT:    move.l (a,%pc), [[X:%d[0-9]]]
; CHECK-NEXT:    move.l [[SAVED]], %sp
; CHECK-NEXT:    suba.l #8, %sp
; CHECK-NEXT:    move.l (12,%a6), [[D:%d[0-9]]]
; CHECK-NEXT:    move.l [[D]], (4,%sp)
; CHECK-NEXT:    move.l [[X]], (%sp)
; CHECK-NEXT:    jsr __umodsi3
; CHECK-NEXT:    adda.l #8, %sp
  %saved = call ptr @llvm.stacksave()
  %v = alloca i8, i32 %n
  call void @use(ptr %v)
  %x = load volatile i32, ptr @a
  call void @llvm.stackrestore(ptr %saved)
  %r = urem i32 %x, %d
  ret i32 %r
}

; The stack pointer was saved while the arguments of __udivsi3 were on the
; stack, so that restoring it left those 8 bytes allocated, again on every pass
; through such code.
define i32 @save(i32 %x, i32 %d, ptr %p) nounwind {
; CHECK-LABEL: save:
; CHECK:         move.l %sp, [[SAVED:%d[0-9]]]
; CHECK-NEXT:    suba.l #8, %sp
; CHECK-NOT:     , %sp
; CHECK-NOT:     move.l %sp,
; CHECK:         jsr __udivsi3
; CHECK-NEXT:    adda.l #8, %sp
; CHECK:         jsr use
; CHECK-NEXT:    adda.l #8, %sp
; CHECK-NEXT:    move.l [[SAVED]], %sp
  %saved = call ptr @llvm.stacksave()
  store ptr %saved, ptr %p
  %q = udiv i32 %x, %d
  %v = alloca i8, i32 %q
  call void @use(ptr %v)
  call void @llvm.stackrestore(ptr %saved)
  ret i32 %q
}
