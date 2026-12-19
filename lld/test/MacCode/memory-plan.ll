; The C library's memory plan (the Mac SDK's macmem.h): the linker resolves
; the program's __mac_memory_config from --pool and the other options, the
; environment, the program's values and the defaults, writes it back with
; MEMC_LINKED, and computes the SIZE resource from it. As the SDK's
; codelink.py (macres.py) does, byte for byte. The whole image counts against
; the partition, and there are no MP proxies on 68k.

; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llc -filetype=obj und.ll -o und.o
; RUN: llc -filetype=obj none.ll -o none.o
; RUN: llc -filetype=obj short.ll -o short.o

;; Undeclared, with threads: the 68k defaults (2 threads, no proxies), the
;; stale linker flags and the reserved words cleared, at least 1024 KiB.
; RUN: code-ld -o und.bin und.o 2>&1 | count 0
; RUN: %python %S/../PEF/Inputs/meminfo.py und.bin | FileCheck %s --check-prefix=UND
; UND:      SIZE -1: flags 18c0 size 1024 min 1024
; UND-NEXT: CODE 1 +{{[0-9]+}}: MEMC flags 8000 pool 196608 pool_min 65536 toolbox 65536 threads 2 proxies 0 thread_stack 65536 overflow_max 0 size 1024 min 1024 reserved 0000000000000000

;; --proxies is taken but cleared, with its flag; --threads is pre-made.
; RUN: code-ld -o prox.bin und.o --proxies 3 --threads 1
; RUN: %python %S/../PEF/Inputs/meminfo.py prox.bin | FileCheck %s --check-prefix=PROX
; PROX:      SIZE -1: flags 18c0 size 448 min 320
; PROX-NEXT: MEMC flags c020 pool 196608 pool_min 65536 toolbox 65536 threads 1 proxies 0 thread_stack 65536 overflow_max 0 size 448 min 320

;; Options and the environment; the stack options still go to
;; __mac_stack_config, and --stack counts in the plan.
; RUN: env MAC_TOOLBOX=100 MAC_POOL=1000 code-ld -o opts.bin und.o --pool=300 \
; RUN:   --mem-flags no-overflow,strict-threads --stack 32768 --stack-paint
; RUN: %python %S/../PEF/Inputs/meminfo.py opts.bin | FileCheck %s --check-prefix=OPTS
; OPTS:      SIZE -1: flags 18c0 size 640 min 416
; OPTS-NEXT: MEMC flags c006 pool 307200 pool_min 76800 toolbox 102400 threads 2 proxies 0 thread_stack 65536 overflow_max 0 size 640 min 416
; RUN: od -A n -t x1 -v opts.bin | tr -d '\n' | FileCheck %s --check-prefix=STAK
; STAK: 53 54 41 4b 00 00 80 00 00 00 00 01

;; A declared plan below a given --size: the minimum is the plan's.
; RUN: code-ld -o decl.bin und.o --threads 0 --size 300
; RUN: %python %S/../PEF/Inputs/meminfo.py decl.bin | FileCheck %s --check-prefix=DECL
; DECL: SIZE -1: flags 18c0 size 300 min 256

;; An undeclared plan takes a smaller --size, with a note.
; RUN: code-ld -o small.bin und.o --size 200 2>&1 | FileCheck %s --check-prefix=SMALL
; SMALL: code-ld: note: a partition of 200 KiB is below the 400 KiB the C library's pool of 64 KiB needs; the pool shrinks to fit

;; A SIZE resource of the program's own replaces the linker's, also over --size.
; RUN: code-ld -o prog.bin und.o --threads 3 --program-size 256 --size 5000 2>&1 \
; RUN:   | FileCheck %s --check-prefix=PROG
; RUN: %python %S/../PEF/Inputs/meminfo.py prog.bin | FileCheck %s --check-prefix=PROGSIZE
; PROG: code-ld: note: the program's own SIZE resource asks for 256 KiB, below the 464 KiB its memory plan needs
; PROGSIZE: SIZE -1: flags 18c0 size 256 min 256

;; A code resource has no plan: the structure stays as the program wrote it.
; RUN: code-ld --code res.code --code-resource INIT,5 und.o --pool 300
; RUN: od -A n -t x1 -v res.code | tr -d '\n' | FileCheck %s --check-prefix=RES
; RES: 4d 45 4d 43 00 01 80 60 00 00 00 00 00 00 00 00 00 00 00 00 ff ff ff ff 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 02 00 00 00 03 00 00 00 04

;; A size of 0 means the default, to the C library (pool.c) and so to the
;; linker, which computes the partition with the default pool, Toolbox heap
;; and thread stack, not with 0.
; RUN: env SOURCE_DATE_EPOCH=0 code-ld -o zero.bin --name zero und.o \
; RUN:   --pool 0 --toolbox 0 --thread-stack 0 --threads 2
; RUN: env SOURCE_DATE_EPOCH=0 MAC_POOL=0 MAC_TOOLBOX=0 MAC_THREAD_STACK=0 \
; RUN:   code-ld -o zeroenv.bin --name zero und.o --threads 2
; RUN: cmp zero.bin zeroenv.bin
; RUN: %python %S/../PEF/Inputs/meminfo.py zero.bin | FileCheck %s --check-prefix=ZERO
; ZERO: MEMC flags c020 pool 196608 pool_min 65536 toolbox 65536 threads 2 proxies 0 thread_stack 65536

;; A smaller structure (st_size 32, an older or hand-written definition) is
;; refused: writing the plan back would change the data after it.
; RUN: not code-ld -o e.bin short.o 2>&1 | FileCheck %s --check-prefix=SHORT
; SHORT: error: __mac_memory_config is 32 bytes; the C library's structure (macmem.h) is 48

;; Without the structure the options and the environment change nothing.
; RUN: env SOURCE_DATE_EPOCH=0 code-ld -o none1.bin --name none none.o
; RUN: env SOURCE_DATE_EPOCH=0 MAC_POOL=x code-ld -o none2.bin --name none \
; RUN:   none.o --pool 4096 --mem-flags bad --program-size 64
; RUN: cmp none1.bin none2.bin

;; Errors.
; RUN: env MAC_POOL=x not code-ld -o e.bin und.o 2>&1 | FileCheck %s --check-prefix=E1
; RUN: not code-ld -o e.bin und.o --pool 4096 --size 512 2>&1 | FileCheck %s --check-prefix=E2
; E1: error: MAC_POOL='x': give a whole number
; E2: error: --size 512: the declared memory needs a partition of at least 1360 KiB (pool 1024 KiB at the least)

;--- und.ll
target triple = "m68k-apple-macos"

;; Version 1 with stale linker flags (linked, threads-set, proxies-set),
;; threads and proxies left to the linker (0xffff), sizes and reserved words
;; not yet written.
@__mac_memory_config = global [12 x i32] [i32 1296387395, i32 98400, i32 0, i32 0, i32 0, i32 -1, i32 0, i32 0, i32 1, i32 2, i32 3, i32 4]
@__mac_stack_config = global [3 x i32] [i32 1398030667, i32 0, i32 0]

define void @__start() {
  %r = call i32 @main()
  ret void
}

define i32 @main() {
  %a = load volatile i32, ptr @__mac_memory_config
  %b = load volatile i32, ptr @__mac_stack_config
  call void @pthread_create()
  ret i32 %a
}

define void @pthread_create() {
  ret void
}

;--- none.ll
target triple = "m68k-apple-macos"

@__mac_stack_config = global [3 x i32] [i32 1398030667, i32 0, i32 0]

define void @__start() {
  %r = call i32 @main()
  ret void
}

define i32 @main() {
  %a = load volatile i32, ptr @__mac_stack_config
  ret i32 %a
}

;--- short.ll
target triple = "m68k-apple-macos"

;; 32 bytes, then other data.
@__mac_memory_config = global [8 x i32] [i32 1296387395, i32 65536, i32 0, i32 0, i32 0, i32 -1, i32 0, i32 0]
@neighbour = global [4 x i32] [i32 -1431655766, i32 -1145324613, i32 -858993460, i32 -572662307]

define void @__start() {
  %r = call i32 @main()
  ret void
}

define i32 @main() {
  %a = load volatile i32, ptr @__mac_memory_config
  %b = load volatile i32, ptr @neighbour
  %c = add i32 %a, %b
  ret i32 %c
}
