; A va_arg instruction (VAArgInst) in game-layout IR (layout_bridge must refuse). Hand-written: clang
; lowers va_arg inline for ARM, other frontends or passes may not.
target datalayout = "e-m:e-p:32:32-Fi8-i64:64-v128:64:128-a:0:32-n32-S64"
target triple = "armv7a-unknown-linux-gnueabihf"

define i32 @next_int(ptr %ap) {
entry:
  %v = va_arg ptr %ap, i32
  ret i32 %v
}
