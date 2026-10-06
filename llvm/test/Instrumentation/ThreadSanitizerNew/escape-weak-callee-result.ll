; Shape 47: EA read what a call returns off the callee's body even when the
; linker may replace that body. @pool_get_weak returns fresh memory, so its
; result was local and the write to it elided; a strong pool_get in another
; unit, returning a shared buffer, is what runs.
;
; @use_weak: the write through the weak callee's result stays.
; @use_strong (positive twin): the same body with external linkage is the one
; that runs; its result is fresh and the write is elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare noalias ptr @malloc(i64)

define weak ptr @pool_get_weak() {
  %p = call ptr @malloc(i64 16)
  ret ptr %p
}

define ptr @pool_get_strong() {
  %p = call ptr @malloc(i64 16)
  ret ptr %p
}

; CHECK-LABEL: define void @use_weak(
; CHECK: call void @__tsan_write4(ptr {{%p[0-9]*}})
define void @use_weak() sanitize_thread {
  %p = call ptr @pool_get_weak()
  store i32 1, ptr %p, align 4
  ret void
}

; CHECK-LABEL: define void @use_strong(
; CHECK-NOT: call void @__tsan_write4
; CHECK: ret void
define void @use_strong() sanitize_thread {
  %p = call ptr @pool_get_strong()
  store i32 1, ptr %p, align 4
  ret void
}
