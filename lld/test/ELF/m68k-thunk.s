# REQUIRES: m68k
## A call or a branch with a PLT16 relocation (as OS-9 code makes them)
## reaches 32K. A thunk takes it to a function that is further away. The
## thunk changes no register: pea (thunk,%pc); add.l #dest-thunk,(%sp); rts.

# RUN: rm -rf %t && split-file %s %t && cd %t
# RUN: llvm-mc -filetype=obj -triple=m68k a.s -o a.o
# RUN: ld.lld -m m68kelf -T lds a.o -o a
# RUN: llvm-objdump -d --no-show-raw-insn a | FileCheck %s
# RUN: llvm-objdump -s -j .text_low a | FileCheck %s --check-prefix=THUNK
# RUN: llvm-nm a | FileCheck %s --check-prefix=SYMS

## far is 128K away: the call and the branch go to its thunk. near is in
## range: no thunk.
# CHECK:      <_start>:
# CHECK-NEXT:   10000: jsr (30,%pc)
# CHECK-NEXT:   10004: jsr (10,%pc)
# CHECK-NEXT:   10008: bra .+24
# CHECK-NEXT:   1000c: jsr (6,%pc)

## The thunk of weakfn (undefined, at 0) at 0x10014 and the thunk of far at
## 0x10020: 487a fffe (pea), 0697 <offset> (add.l), 4e75 (rts).
## 0x10020 + 0x1ffe0 = 0x30000.
# THUNK:      10010 4e754afc 487afffe 0697fffe ffec4e75
# THUNK-NEXT: 10020 487afffe 06970001 ffe04e75

# SYMS: 00010020 t __M68kThunk_far
# SYMS: 00010014 t __M68kThunk_weakfn

#--- a.s
	.section .text_low,"ax",@progbits
	.globl _start
_start:
	jsr	(far@PLT,%pc)
	jsr	(near@PLT,%pc)
	bra	far@PLT
	jsr	(weakfn@PLT,%pc)
near:
	rts

	.section .text_high,"ax",@progbits
	.globl far
far:
	rts
	.weak weakfn

#--- lds
SECTIONS {
  .text_low 0x10000 : { *(.text_low) }
  .text_high 0x30000 : { *(.text_high) }
}
