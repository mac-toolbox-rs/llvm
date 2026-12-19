; Merging two interposable functions moves the body to a new private function
; and leaves the two names as thunks or aliases. The GUID (!guid) of a name
; must go with the name: the private function must not keep the GUID of the
; function whose body it took, or the module summary built afterwards (as for
; ThinLTO, or when rustc writes bitcode for -C save-temps) has two values with
; the same GUID and asserts.

; RUN: opt -S -passes=assign-guid,mergefunc < %s | FileCheck %s --check-prefixes=CHECK,THUNK
; RUN: opt -S -passes=assign-guid,mergefunc -mergefunc-use-aliases < %s | FileCheck %s --check-prefixes=CHECK,ALIAS

; RUN: opt -passes='assign-guid,mergefunc,name-anon-globals,assign-guid' -module-summary %s -o %t.thunk.bc
; RUN: llvm-dis -o - %t.thunk.bc | FileCheck %s --check-prefix=SUMMARY
; RUN: opt -passes='assign-guid,mergefunc,name-anon-globals,assign-guid' -mergefunc-use-aliases -module-summary %s -o %t.alias.bc
; RUN: llvm-dis -o - %t.alias.bc | FileCheck %s --check-prefix=SUMMARY

; The thunks keep the GUIDs of their names; the private body has none.
; ALIAS-DAG: @sum = weak unnamed_addr alias i32 (i32, i32), ptr @0
; ALIAS-DAG: @add = weak unnamed_addr alias i32 (i32, i32), ptr @0
; CHECK: define private i32 @0(i32 %x, i32 %y) unnamed_addr {
; THUNK: define weak i32 @sum(i32 %0, i32 %1) unnamed_addr !guid [[SUM:![0-9]+]] {
; THUNK: define weak i32 @add(i32 %0, i32 %1) unnamed_addr !guid [[ADD:![0-9]+]] {
; MD5("sum") and MD5("add"), the GUIDs of the names before the merge.
; THUNK-DAG: [[SUM]] = !{i64 -1973632818483600867}
; THUNK-DAG: [[ADD]] = !{i64 2232412992676883508}

; SUMMARY-DAG: gv: (name: "sum"
; SUMMARY-DAG: gv: (name: "add"
; SUMMARY-DAG: gv: (name: "anon.{{[0-9a-f]+}}.0"

define weak i32 @sum(i32 %x, i32 %y) unnamed_addr {
  %sum = add i32 %x, %y
  %sum2 = add i32 %sum, %y
  %sum3 = add i32 %sum2, %y
  ret i32 %sum3
}

define weak i32 @add(i32 %x, i32 %y) unnamed_addr {
  %sum = add i32 %x, %y
  %sum2 = add i32 %sum, %y
  %sum3 = add i32 %sum2, %y
  ret i32 %sum3
}
