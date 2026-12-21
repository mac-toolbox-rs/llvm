; RUN: llc -mtriple=m68k-apple-macos -stop-after=finalize-isel < %s -o - | FileCheck %s

; Popping the result of a Pascal function off the stack writes only as much of D0
; as the result has, and sets the condition codes.

declare m68k_pascalcc i8 @byte()
declare m68k_pascalcc i16 @word()
declare m68k_pascalcc i32 @long()

; CHECK-LABEL: name: get_byte
; CHECK: PASCAL_POP8 implicit-def $sp, implicit-def $bd0, implicit-def {{(dead )?}}$ccr, implicit $sp
define i8 @get_byte() {
  %r = call m68k_pascalcc i8 @byte()
  ret i8 %r
}

; CHECK-LABEL: name: get_word
; CHECK: PASCAL_POP16 implicit-def $sp, implicit-def $wd0, implicit-def {{(dead )?}}$ccr, implicit $sp
define i16 @get_word() {
  %r = call m68k_pascalcc i16 @word()
  ret i16 %r
}

; CHECK-LABEL: name: get_long
; CHECK: PASCAL_POP32 implicit-def $sp, implicit-def $d0, implicit-def {{(dead )?}}$ccr, implicit $sp
define i32 @get_long() {
  %r = call m68k_pascalcc i32 @long()
  ret i32 %r
}
