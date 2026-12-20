; RUN: llvm-mc -triple=m68k -mcpu=M68020 -filetype=obj %s -o %t
; RUN: llvm-objdump -d -r %t | FileCheck %s

; The base displacement of the full extension format is relative to the
; extension word, the word before it, but its fixup was relative to its own
; address, so every displacement to a label was 2 short: `jsr (sym,%pc)`
; called 2 bytes before sym.

; The PC is 0x2 and sym is 0x20.
; CHECK: 0: 41 fb 09 70 00 00 00 1e lea (30,%pc), %a0
lea (sym,%pc), %a0
; CHECK: 8: 4e bb 09 70 00 00 00 16 jsr (22,%pc)
jsr (sym,%pc)
; CHECK: 10: 41 fb 0d 30 00 00 00 0e lea (14,%pc,%d0.L*4), %a0
lea (sym,%pc,%d0*4), %a0
; CHECK: 18: 41 fb 09 70 00 00 00 00 lea (0,%pc), %a0
; CHECK-NEXT: 0000001c: R_68K_PC32 ext+0x2
lea (ext,%pc), %a0
; CHECK: <sym>:
sym:
  nop
