; RUN: llc -mtriple=m68k -mcpu=M68010 -filetype=obj < %s \
; RUN:   | llvm-objdump -d --mcpu=M68010 - \
; RUN:   | FileCheck %s
; RUN: not llc -mtriple=m68k -filetype=obj < %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --check-prefix=M68000
; RUN: not llc -mtriple=m68k -mcpu=M68000 -filetype=obj < %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --check-prefix=M68000

; Inline assembly that reads SR or CCR (as Rust's asm! does) is assembled to
; the right instruction. Move from CCR, which the 68000 does not have, is an
; error there instead of being emitted as `move.w %d0, %d0` (0x3000), and
; move from SR is accepted with no CPU named.

; CHECK-LABEL: <sr>:
; CHECK:       40 c0 move.w %sr, %d0
define i16 @sr() {
  %v = call i16 asm sideeffect "move.w %sr, $0", "=d"()
  ret i16 %v
}

; CHECK-LABEL: <ccr>:
; CHECK:       42 c0 move.w %ccr, %d0
; M68000-NOT:  error:
; M68000:      error: instruction requires a CPU feature not currently enabled
; M68000-NEXT: move.w %ccr, %d0
; M68000-NOT:  error:
define i16 @ccr() {
  %v = call i16 asm sideeffect "move.w %ccr, $0", "=d"()
  ret i16 %v
}
