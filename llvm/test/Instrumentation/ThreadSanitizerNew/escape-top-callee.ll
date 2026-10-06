; A callee whose operand the object walk cannot resolve has Top in that block.
; Its own queries answer "escaped" there, but its summary asked about each
; argument by name, so a caller took the argument for unescaped. @pub
; masked-loads a vector of pointers from its argument and masked-stores it to a
; global: &x reaches another thread, and @caller's write to x was elided (audit
; A11's M1, AVX2 LoopVectorize's shape; reproduced at IR level, 26 Sep). With
; Top anywhere in a function, its summary now escapes every argument. OFF pins
; the old behaviour behind -tsan-ea-top-escapes-args=false, used only to
; measure the cost. @caller_twin passes the same kind of slot to @peek, which
; only loads from it: no Top, and x stays local in both runs.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-top-escapes-args=false -S | FileCheck %s --check-prefix=OFF

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@gv2 = global [2 x ptr] zeroinitializer, align 16
declare <2 x ptr> @llvm.masked.load.v2p0.p0(ptr, i32 immarg, <2 x i1>, <2 x ptr>)
declare void @llvm.masked.store.v2p0.p0(<2 x ptr>, ptr, i32 immarg, <2 x i1>)

define internal void @pub(ptr nocapture readonly %a) noinline {
  %v = call <2 x ptr> @llvm.masked.load.v2p0.p0(ptr %a, i32 8, <2 x i1> <i1 true, i1 true>, <2 x ptr> poison)
  call void @llvm.masked.store.v2p0.p0(<2 x ptr> %v, ptr @gv2, i32 16, <2 x i1> <i1 true, i1 true>)
  ret void
}

define internal void @peek(ptr nocapture readonly %a) noinline {
  %v = load ptr, ptr %a, align 8
  ret void
}

; CHECK-LABEL: define void @caller(
; CHECK:         call void @__tsan_write8(ptr %x)
; CHECK-NEXT:    store i64 1, ptr %x, align 8
; OFF-LABEL:   define void @caller(
; OFF-NOT:       call void @__tsan_write8(ptr %x)
; OFF:           store i64 1, ptr %x, align 8
define void @caller() sanitize_thread {
  %x = alloca i64, align 8
  %arr = alloca [2 x ptr], align 16
  store ptr %x, ptr %arr, align 16
  %a1 = getelementptr inbounds [2 x ptr], ptr %arr, i64 0, i64 1
  store ptr null, ptr %a1, align 8
  call void @pub(ptr %arr)
  store i64 1, ptr %x, align 8
  ret void
}

; CHECK-LABEL: define void @caller_twin(
; CHECK-NOT:     call void @__tsan_write8(ptr %x)
; CHECK:         store i64 1, ptr %x, align 8
; OFF-LABEL:   define void @caller_twin(
; OFF-NOT:       call void @__tsan_write8(ptr %x)
; OFF:           store i64 1, ptr %x, align 8
define void @caller_twin() sanitize_thread {
  %x = alloca i64, align 8
  %arr = alloca [2 x ptr], align 16
  store ptr %x, ptr %arr, align 16
  %a1 = getelementptr inbounds [2 x ptr], ptr %arr, i64 0, i64 1
  store ptr null, ptr %a1, align 8
  call void @peek(ptr %arr)
  store i64 1, ptr %x, align 8
  ret void
}
