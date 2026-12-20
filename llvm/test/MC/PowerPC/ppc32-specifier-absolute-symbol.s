# A relocation specifier on a symbol set to a constant keeps the symbol in the
# relocation: an absolute symbol has no section symbol to stand for it. This
# used to crash in the ELF object writer.
# RUN: llvm-mc -triple powerpc -filetype=obj %s -o - \
# RUN:   | llvm-readelf -rs - | FileCheck %s

# CHECK:      00000000 {{.*}} R_PPC_PLTREL24 00000008 x + 0
# CHECK:      LOCAL DEFAULT ABS x

	bl	x@PLT
	.set	x, 8
