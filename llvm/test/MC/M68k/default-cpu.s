; With no CPU named, the assembler and the disassembler use the 68000, as the
; code generator does. clang's integrated assembler names no CPU for m68k, so
; this is what an assembly file gets. Without it, move from SR, which needs the
; 68000 feature, was matched by move.w %d0, %d1 (0x3200) instead, and the
; disassembler printed <unknown> for it.

; RUN: llvm-mc -triple=m68k -show-encoding %s | FileCheck %s
; RUN: llvm-mc -triple=m68k -filetype=obj %s -o %t.o
; RUN: llvm-objdump -d %t.o | FileCheck %s --check-prefix=DIS

; CHECK:      move.w  %sr, %d1
; CHECK-SAME: encoding: [0x40,0xc1]
; DIS:        40 c1   move.w %sr, %d1
move.w	%sr, %d1

; CHECK:      move.w  %sr, (%a0)
; CHECK-SAME: encoding: [0x40,0xd0]
; DIS-NEXT:   40 d0   move.w %sr, (%a0)
move.w	%sr, (%a0)

; CHECK:      move.w  %d1, %sr
; CHECK-SAME: encoding: [0x46,0xc1]
; DIS-NEXT:   46 c1   move.w %d1, %sr
move.w	%d1, %sr
