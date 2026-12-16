target datalayout = "E-m:a-p:32:32-Fi32-i64:64-n32-f64:32:64"
target triple = "powerpc-apple-macos9"

@counter = global i32 7

define i32 @helper(i32 %x) {
  %c = load i32, ptr @counter
  %r = add i32 %x, %c
  ret i32 %r
}
