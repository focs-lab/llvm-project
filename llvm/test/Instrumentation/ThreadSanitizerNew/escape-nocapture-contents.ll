; Shape 48: 'nocapture' says a callee keeps no copy of the pointer, not that it
; keeps none of what the pointer points to. @publish (nocapture readonly, as
; FunctionAttrs infers for `memcpy(&g_ptr, c, 8)` lowered to an i64 copy)
; copies the caller's pointer out of *c into @g_ptr; @unbox returns it. The
; caller's local, whose address the box held, was left local because the
; nocapture argument was never looked up in the callee's summary.
;
; Negatives (the write to local stays): @via_publish, @via_unbox (which
; publishes the result).
; Positive twin: @via_peek calls a callee that reads *c without publishing
; it; local stays local and its write is elided.

; The integer-copy closure (-tsan-ea-integer-copies-escape, on by default) also
; escapes memory whose loaded integers are passed to a call, returned or
; stored. This test's controls do that with plain data, and it checks another
; rule, so it runs with the closure off; the closure has its own test
; (escape-loaded-contents.ll).
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-integer-copies-escape=false -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g_ptr = global ptr null, align 8
@g_int = global i64 0, align 8

define void @publish(ptr nocapture readonly %c) {
  %v = load i64, ptr %c, align 8
  store i64 %v, ptr @g_ptr, align 8
  ret void
}

define ptr @unbox(ptr nocapture readonly %c) {
  %v = load ptr, ptr %c, align 8
  ret ptr %v
}

define void @peek(ptr nocapture readonly %c) {
  %v = load ptr, ptr %c, align 8
  %i = load i32, ptr %v, align 4
  %w = sext i32 %i to i64
  store i64 %w, ptr @g_int, align 8
  ret void
}

; CHECK-LABEL: define void @via_publish(
; CHECK: call void @__tsan_write4(ptr %local)
define void @via_publish() sanitize_thread {
  %local = alloca i32, align 4
  %box = alloca ptr, align 8
  store ptr %local, ptr %box, align 8
  call void @publish(ptr %box)
  store i32 1, ptr %local, align 4
  ret void
}

; CHECK-LABEL: define void @via_unbox(
; CHECK: call void @__tsan_write4(ptr %local)
define void @via_unbox() sanitize_thread {
  %local = alloca i32, align 4
  %box = alloca ptr, align 8
  store ptr %local, ptr %box, align 8
  %p = call ptr @unbox(ptr %box)
  store ptr %p, ptr @g_ptr, align 8
  store i32 1, ptr %local, align 4
  ret void
}

; CHECK-LABEL: define void @via_peek(
; CHECK-NOT: call void @__tsan_write4(ptr %local)
; CHECK: ret void
define void @via_peek() sanitize_thread {
  %local = alloca i32, align 4
  %box = alloca ptr, align 8
  store ptr %local, ptr %box, align 8
  call void @peek(ptr %box)
  store i32 1, ptr %local, align 4
  ret void
}
