| Relocations at the limits of their fields and sections, and weak symbols.
| RUN: rm -rf %t && split-file %s %t && cd %t
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj start.s -o start.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj vals.s -o vals.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj abs.s -o abs.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj far.s -o far.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj weak16.s -o weak16.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj weak32.s -o weak32.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj common.s -o common.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj weakdef.s -o weakdef.o

|| An absolute value fits with or without a sign: -1, a trap word, -128.
| RUN: code-ld --code abs.code start.o abs.o vals.o
| RUN: od -A d -t x1 abs.code | FileCheck %s --check-prefix=ABS
| ABS: ff ff a9 f4 80 ff
| RUN: not code-ld --code far.code start.o far.o vals.o 2>&1 | FileCheck %s --check-prefix=FAR
| FAR: error: far.o: .data+0x0: value does not fit the relocation

|| The code compares the address of an undefined weak function with 0, which 16
|| bits relative to the code cannot give. macapp.py looks for these words.
| RUN: not code-ld --code w.code start.o weak16.o 2>&1 | FileCheck %s --check-prefix=WEAK16
| WEAK16: error: weak16.o: .data+0x0: 16-bit PC-relative reference to undefined weak symbol opt: compile with -mcmodel=large
| RUN: code-ld --code w.code start.o weak32.o

|| A common symbol is stronger than a weak definition, in either order, and the
|| weak one's section goes.
| RUN: code-ld --code c.code --map c.map start.o common.o weakdef.o
| RUN: code-ld --code d.code --map d.map start.o weakdef.o common.o
| RUN: FileCheck %s --check-prefix=COMMON < c.map && cmp c.map d.map
| COMMON: [[#%x,S:]] r shared
| COMMON-NEXT: {{0*}}[[#%x,S+64]] a __reloc_table

#--- start.s
	.section .text.__start,"ax",@progbits
	.globl __start, main
__start:
	.short 0x41f9
	.long root
main:
	rts
#--- abs.s
	.globl root
	.data
root:
	.short minus1
	.short trap
	.byte minus128
	.byte byte255
#--- vals.s
	.globl minus1, trap, minus128, byte255, large
	.set minus1, -1
	.set trap, 0xa9f4
	.set minus128, -128
	.set byte255, 255
	.set large, 0x12345
#--- far.s
	.globl root
	.data
root:
	.short large
#--- weak16.s
	.globl root
	.weak opt
	.data
root:
	.short opt@PLT-.
#--- weak32.s
	.globl root
	.weak opt
	.data
root:
	.long opt
#--- common.s
	.comm shared,64,4
	.globl root
	.data
root:
	.long shared
#--- weakdef.s
	.weak shared
	.section .data.shared,"aw",@progbits
shared:
	.long 7
