; A vector of pointers loaded from a local array and stored to a global by
; llvm.masked.store publishes every pointer in it (EA-P3 of audit A8). The
; call's operand was looked at only if it was a pointer, so the vector
; published nothing, and the write to x, whose address the array holds, was
; elided although x is published after it. @vec_nothing_to_x is the twin: x's
; address goes into another local that is never published, and the array holds
; null, so x is captured (capture tracking alone keeps its write) but never
; escapes, and escape analysis still elides the write. @vec_to_local_callee:
; the vector goes to a function of this module, whose summary has no entry for
; a vector parameter; it escapes as for any callee.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@gv2 = global [2 x ptr] zeroinitializer, align 16
declare void @llvm.masked.store.v2p0.p0(<2 x ptr>, ptr, i32 immarg, <2 x i1>)

; CHECK-LABEL: @vec_publishes_x(
; CHECK:       call void @__tsan_write8(ptr %x)
; CHECK-NEXT:  store i64 1, ptr %x
define void @vec_publishes_x() sanitize_thread {
entry:
  %x = alloca i64, align 8
  %arr = alloca [2 x ptr], align 16
  store ptr %x, ptr %arr, align 16
  %a1 = getelementptr inbounds [2 x ptr], ptr %arr, i64 0, i64 1
  store ptr null, ptr %a1, align 8
  store i64 1, ptr %x, align 8
  br label %pub
pub:
  %v = load <2 x ptr>, ptr %arr, align 16
  call void @llvm.masked.store.v2p0.p0(<2 x ptr> %v, ptr @gv2, i32 16, <2 x i1> <i1 true, i1 true>)
  ret void
}

; CHECK-LABEL: @vec_nothing_to_x(
; CHECK-NOT:   call void @__tsan_write8(ptr %x)
; CHECK:       store i64 1, ptr %x
define void @vec_nothing_to_x() sanitize_thread {
entry:
  %x = alloca i64, align 8
  %arr = alloca [2 x ptr], align 16
  %keep = alloca ptr, align 8
  store ptr %x, ptr %keep, align 8
  store ptr null, ptr %arr, align 16
  %a1 = getelementptr inbounds [2 x ptr], ptr %arr, i64 0, i64 1
  store ptr null, ptr %a1, align 8
  store i64 1, ptr %x, align 8
  br label %pub
pub:
  %v = load <2 x ptr>, ptr %arr, align 16
  call void @llvm.masked.store.v2p0.p0(<2 x ptr> %v, ptr @gv2, i32 16, <2 x i1> <i1 true, i1 true>)
  ret void
}

define internal void @keep_vec(<2 x ptr> %v) noinline {
  store <2 x ptr> %v, ptr @gv2, align 16
  ret void
}

; CHECK-LABEL: @vec_to_local_callee(
; CHECK:       call void @__tsan_write8(ptr %x)
; CHECK-NEXT:  store i64 1, ptr %x
define void @vec_to_local_callee() sanitize_thread {
entry:
  %x = alloca i64, align 8
  %arr = alloca [2 x ptr], align 16
  store ptr %x, ptr %arr, align 16
  %a1 = getelementptr inbounds [2 x ptr], ptr %arr, i64 0, i64 1
  store ptr null, ptr %a1, align 8
  store i64 1, ptr %x, align 8
  br label %pub
pub:
  %v = load <2 x ptr>, ptr %arr, align 16
  call void @keep_vec(<2 x ptr> %v)
  ret void
}
