; The memory-plan test vectors of the Mac SDK (tools/link/memory-vectors.json,
; copied to PEF/Inputs/), which its macres.py passes: each 68k vector linked
; with code-ld must give the same structure, SIZE resource, notes or error.
; PEF/memory-vectors.test runs the PowerPC vectors.

; RUN: rm -rf %t
; RUN: %python %S/../PEF/Inputs/memory-vectors.py 68k \
; RUN:   %S/../PEF/Inputs/memory-vectors.json %t llc code-ld | FileCheck %s
; CHECK: 7 of 7 68k memory vectors agree
