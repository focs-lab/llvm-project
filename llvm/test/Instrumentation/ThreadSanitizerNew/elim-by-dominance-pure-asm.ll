; -tsan-de-pure-asm-nosync: inline assembly with no side effects that touches
; no memory (bswap, a shift) cannot call into the program or the runtime, so
; it does not block dominance-based elimination. Assembly marked sideeffect,
; or assembly that may access memory, still does.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-pure-asm-nosync -S | FileCheck %s --check-prefixes=CHECK,ON

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4

; CHECK-LABEL: @across_pure_asm(
; OFF:         call void @__tsan_write4(ptr @x)
; ON:         call void @__tsan_write4_keep(ptr @x)
; CHECK-NEXT:    store i32 1, ptr @x
; OFF:           call void @__tsan_write4(ptr @x)
; ON-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         store i32 %r, ptr @x
define void @across_pure_asm() sanitize_thread {
  store i32 1, ptr @x, align 4
  %r = call i32 asm "bswap   $0", "=r,0,~{dirflag},~{fpsr},~{flags}"(i32 5) #0
  store i32 %r, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_sideeffect_asm(
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 1, ptr @x
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 %r, ptr @x
define void @across_sideeffect_asm() sanitize_thread {
  store i32 1, ptr @x, align 4
  %r = call i32 asm sideeffect "bswap   $0", "=r,0,~{dirflag},~{fpsr},~{flags}"(i32 5) #0
  store i32 %r, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_memory_asm(
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 1, ptr @x
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 %r, ptr @x
define void @across_memory_asm() sanitize_thread {
  store i32 1, ptr @x, align 4
  %r = call i32 asm "bswap   $0", "=r,0,~{memory},~{dirflag},~{fpsr},~{flags}"(i32 5) #1
  store i32 %r, ptr @x, align 4
  ret void
}

attributes #0 = { nounwind memory(none) }
; Nounwind, so that the pass keeps it a call (a call that may throw becomes an
; invoke), but it may access memory.
attributes #1 = { nounwind }
