// RUN: %clang_cc1 -triple m68k-apple-macos -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,MAC
// RUN: %clang_cc1 -triple m68k-apple-macos -target-abi align-int -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,INT
// RUN: %clang -### --target=m68k-apple-macos -malign-int -c %s 2>&1 | FileCheck %s --check-prefix=DRIVER
// RUN: not %clang -### --target=m68k-linux-gnu -malign-int -c %s 2>&1 | FileCheck %s --check-prefix=ERR

// DRIVER: "-target-abi" "align-int"
// ERR: unsupported option '-malign-int' for target

// MAC: target datalayout = "E-m:e-p:32:16:32-{{.*}}-S16"
// INT: target datalayout = "E-m:e-p:32:32:32-{{.*}}-S32"

struct plain { char c; int i; double d; short s; };
int size_plain = sizeof(struct plain);
int align_ptr = _Alignof(void *);
// MAC: @size_plain = global i32 16, align 2
// MAC: @align_ptr = global i32 2, align 2
// INT: @size_plain = global i32 20, align 4
// INT: @align_ptr = global i32 4, align 4

// The Toolbox's structures keep the Mac's layout.
#pragma options align=mac68k
struct toolbox { char c; int i; double d; short s; };
#pragma options align=reset
int size_toolbox = sizeof(struct toolbox);
// CHECK: @size_toolbox = global i32 16
