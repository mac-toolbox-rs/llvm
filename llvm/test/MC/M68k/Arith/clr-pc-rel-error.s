; RUN: not llvm-mc -triple=m68k %s 2>&1 | FileCheck %s
; RUN: not llvm-mc -triple=m68k -mcpu=M68040 %s 2>&1 | FileCheck %s

; clr takes no PC-relative destination on any CPU; the assembler used to
; accept one.

; CHECK: :[[@LINE+1]]:{{[0-9]+}}: error:
clr.w	(8,%pc)
; CHECK: :[[@LINE+1]]:{{[0-9]+}}: error:
clr.l	(8,%pc,%d0)
; CHECK: :[[@LINE+1]]:{{[0-9]+}}: error:
clr.b	(-2,%pc)
; CHECK-NOT: error
clr.w	(8,%a0)
clr.l	(8,%a0,%d0)
