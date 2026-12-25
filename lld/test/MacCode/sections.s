| Sections that are unusual, and what the linker keeps of them.
| RUN: rm -rf %t && split-file %s %t && cd %t
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj nobits.s -o nobits.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj retain.s -o retain.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj eh1.s -o eh1.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj eh2.s -o eh2.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj eh3.s -o eh3.o
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj huge.s -o huge.o

|| An executable section without contents is in the text, as zeros.
| RUN: code-ld --code nobits.code --map nobits.map nobits.o
| RUN: od -A d -t x1 nobits.code | FileCheck %s --check-prefix=NOBITS
| NOBITS:      0000000 00 00 00 01 4e 75 4e 75 00 00 00 00 00 00 00 00
| NOBITS-NEXT: 0000016 00 00 00 00 00 00 00 04 00 00 00 01 00 00 00 10

|| SHF_GNU_RETAIN keeps a section that nothing refers to, but not the resource
|| records: the tool that runs the linker puts those in the resource fork.
| RUN: code-ld --code retain.code --map retain.map retain.o
| RUN: FileCheck %s --check-prefix=RETAIN --implicit-check-not=dropped --implicit-check-not=record < retain.map
| RETAIN: kept

|| An object whose .eh_frame has only the terminator, as crtend.o, does not end
|| the table before the frames of the objects after it. Neither does the
|| alignment of a section.
| RUN: code-ld --code eh.code --map eh.map --no-gc-sections eh1.o eh2.o eh3.o
| RUN: %python frames.py eh.code eh.map | FileCheck %s --check-prefix=EH
| EH: 2 frames, then the terminator at the end

|| The section that names a group need not be one that is loaded.
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj group.s -o group.o
| RUN: code-ld --code group.code --map group.map group.o
| RUN: FileCheck %s --check-prefix=GROUP < group.map
| GROUP: one
| GROUP: two

|| Nothing in memory is aligned to more than 4 bytes, common symbols included.
| RUN: llvm-mc -triple=m68k-apple-macos -filetype=obj align.s -o align.o
| RUN: code-ld --code align.code align.o 2>&1 | FileCheck %s --check-prefix=ALIGN
| ALIGN: warning: the common symbol buf needs an alignment of 32 bytes, but Mac OS aligns a code resource to 4 at the most

|| A resource map cannot say where a resource is that starts after 16 MiB.
| RUN: not code-ld -o huge.bin --size 40000 huge.o 2>&1 | FileCheck %s --check-prefix=HUGE
| HUGE: error: the resource SIZE -1 would start more than 16 MiB into the resource fork
| RUN: not ls huge.bin

#--- nobits.s
	.section .text.__start,"ax",@progbits
	.globl __start, main
__start:
	rts
main:
	rts
	.section .text.buf,"awx",@nobits
buf:
	.zero 8
	.section .init_array,"aw",@init_array
	.long buf
#--- retain.s
	.section .text.__start,"ax",@progbits
	.globl __start, main
__start:
main:
	rts
	.section .rodata.kept,"aR",@progbits
	.globl kept
kept:
	.long 1
	.section .rodata.dropped,"a",@progbits
	.globl dropped
dropped:
	.long 1
	.section .mac_rsrc,"aR",@progbits
	.globl record
record:
	.long 1
#--- eh1.s
	.section .text.__start,"ax",@progbits
	.globl __start, main
__start:
	rts
main:
	rts
	.section .eh_frame,"a",@progbits
	.long 0
#--- eh2.s
	.text
	.cfi_startproc
	rts
	.cfi_endproc
#--- eh3.s
	.text
	.cfi_startproc
	rts
	.cfi_endproc
	.section .eh_frame,"a",@progbits
	.balign 8
#--- frames.py
import struct, sys
code = open(sys.argv[1], "rb").read()[4:]
at = {l.split()[2]: int(l.split()[0], 16) for l in open(sys.argv[2])}
pos, frames = at["__eh_frame_start"], 0
while (size := struct.unpack_from(">I", code, pos)[0]):
    frames += struct.unpack_from(">I", code, pos + 4)[0] != 0
    pos += 4 + size
where = "at the end" if pos == at["__eh_frame_end"] else "too early"
print(f"{frames} frames, then the terminator {where}")
#--- group.s
	.section .text.__start,"ax",@progbits
	.globl __start, main, one, two
__start:
main:
	rts
	.section .init_array,"aw",@init_array
	.long one, two
	.section .note0,"G",@progbits,.note0,comdat
	.byte 0
	.section .data.one,"awG",@progbits,.note0,comdat
one:
	.long 1
	.section .note1,"G",@progbits,.note1,comdat
	.byte 0
	.section .data.two,"awG",@progbits,.note1,comdat
two:
	.long 2
#--- align.s
	.section .text.__start,"ax",@progbits
	.globl __start, main
__start:
main:
	rts
	.comm buf,64,32
#--- huge.s
	.section .text.__start,"ax",@progbits
	.globl __start, main
__start:
	.short 0x203c
	.long big
main:
	rts
	.bss
big:
	.zero 17000000
