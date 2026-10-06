; -tsan-inline-thr-cse: one load of the ThreadState at the top of the function for the inline entry, the inline tests
; and the inline exits, reloaded after each call that is not one of the instrumentation's own entries (a fiber switch,
; __tsan_switch_to_fiber, changes it). Without the flag every entry, test and exit loads it.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-func-entry-exit -tsan-inline-thr-cse -S | FileCheck %s
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-func-entry-exit -S | FileCheck %s --check-prefix=OFF

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; nounwind: a call that may unwind becomes an invoke with a cleanup exit, which reloads again on the unwind edge.
declare void @ext() nounwind
declare void @__tsan_switch_to_fiber(ptr, i32) nounwind

; Two tests before the call share the first load; the test after the call and the exit use the reload.
; CHECK-LABEL: define void @cse(
; CHECK-COUNT-2: @llvm.threadlocal.address
; CHECK-NOT:     @llvm.threadlocal.address
; CHECK:         ret void
; OFF-LABEL: define void @cse(
; OFF-COUNT-5: @llvm.threadlocal.address
; OFF:         ret void
define void @cse(ptr %p, ptr %q) sanitize_thread {
entry:
  store i32 1, ptr %p, align 4
  store i32 2, ptr %q, align 4
  call void @ext()
  store i32 3, ptr %p, align 4
  ret void
}

; The fiber API is a call like any other: the test after it reloads.
; CHECK-LABEL: define void @fiber(
; CHECK-COUNT-2: @llvm.threadlocal.address
; CHECK-NOT:     @llvm.threadlocal.address
; CHECK:         ret void
define void @fiber(ptr %p, ptr %f) sanitize_thread {
entry:
  store i32 1, ptr %p, align 4
  call void @__tsan_switch_to_fiber(ptr %f, i32 0)
  store i32 2, ptr %p, align 4
  ret void
}

; A call that may unwind becomes an invoke: the reload goes on its normal edge and on its unwind edge, where the
; cleanup's inline exit uses it.
; CHECK-LABEL: define void @unwind(
; CHECK-COUNT-3: @llvm.threadlocal.address
; CHECK-NOT:     @llvm.threadlocal.address
; CHECK:         resume
define void @unwind(ptr %p) sanitize_thread personality ptr @__gxx_personality_v0 {
entry:
  store i32 1, ptr %p, align 4
  call void @may_throw()
  store i32 2, ptr %p, align 4
  ret void
}

declare void @may_throw()
declare i32 @__gxx_personality_v0(...)
