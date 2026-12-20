; A relocation specifier on a symbol set to a constant keeps the symbol in the
; relocation: an absolute symbol has no section symbol to stand for it. This
; used to crash in the ELF object writer, whether the .set came before or
; after the use.
; RUN: llvm-mc -triple m68k -mcpu=M68020 -filetype=obj %s -o - \
; RUN:   | llvm-readelf -rs - | FileCheck %s

; CHECK:      Relocation section '.rela.text'
; CHECK:      00000002 {{.*}} R_68K_GOTOFF32 00000008 x + 0
; CHECK-NEXT: 00000008 {{.*}} R_68K_PLT32    00000008 x + 0
; CHECK-NEXT: 00000010 {{.*}} R_68K_GOTPCREL32 00000008 x + 2
; CHECK-NEXT: 00000016 {{.*}} R_68K_GOTOFF16 00000008 x + 0
; CHECK-NEXT: 0000001a {{.*}} R_68K_PLT16    00000014 y + 0
; CHECK:      Relocation section '.rela.data'
; CHECK-NEXT: Offset
; CHECK-NEXT: 00000000 {{.*}} R_68K_GOTOFF32 00000008 x + 0
; CHECK:      LOCAL DEFAULT ABS x
; CHECK:      LOCAL DEFAULT ABS y

	move.l	#x@GOTOFF, %d0
	bsr.l	x@PLT
	lea	(x@GOTPCREL,%pc), %a0
	move.l	(x@GOTOFF,%a5), %d0
	.set	y, 20
	dbf	%d0, y@PLT
	.set	x, 8
	.data
	.long	x@GOTOFF
