; Top-down: a callee that stores a fresh object into its caller's slot. The
; slot is only passed to a nocapture, writeonly parameter and loaded, so
; capture tracking says it is not captured, and that alone made the callee's
; parameter not escaped: *out = t published nothing, and the write to t before
; it was elided, while the caller loads t from the slot and publishes it
; (EA-P1 of audit A8). Capture tracking now answers only for a parameter the
; callee only reads; the caller's escape analysis escapes the slot. @make_kept
; is the twin: its caller only writes through what the slot holds and passes
; it nowhere, so t stays local and its write elided. (Returning a value loaded
; through t would publish the slot too, under the integer-copy closure.)

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s
; With contents escape on (audit A33c T-c1 item 10): a caller that publishes
; what its slot holds still publishes what the callee stored there.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@gt = global ptr null, align 8
declare noalias ptr @malloc(i64)

; TSan turns the malloc call into an invoke and renames its result, so the
; checks bind the name the pass gives it.
; CHECK-LABEL: @make_published(
; CHECK:       [[T:%[0-9A-Za-z._]+]] = {{call|invoke}} ptr @malloc(i64 4)
; CHECK:       call void @__tsan_write4(ptr [[T]])
; CHECK-NEXT:  store i32 42, ptr [[T]], align 4
define internal void @make_published(ptr nocapture writeonly %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %out, align 8
  ret void
}

; CHECK-LABEL: @make_kept(
; CHECK:       [[K:%[0-9A-Za-z._]+]] = {{call|invoke}} ptr @malloc(i64 4)
; CHECK-NOT:   call void @__tsan_write4(ptr [[K]])
; CHECK:       store i32 42, ptr [[K]], align 4
define internal void @make_kept(ptr nocapture writeonly %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %out, align 8
  ret void
}

define void @publishes() sanitize_thread {
  %slot = alloca ptr, align 8
  call void @make_published(ptr %slot)
  %t = load ptr, ptr %slot, align 8
  store atomic ptr %t, ptr @gt monotonic, align 8
  ret void
}

define void @keeps() sanitize_thread {
  %slot = alloca ptr, align 8
  call void @make_kept(ptr %slot)
  %t = load ptr, ptr %slot, align 8
  store i32 7, ptr %t, align 4
  ret void
}
