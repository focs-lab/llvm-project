; Shape 34: the top-down argument check's fast path asked PointerMayBeCaptured
; about the argument VALUE, not its object. helper(&s.b) after g = &s passes a
; field address that is itself never captured (the callee's parameter is
; nocapture) into an object that is published, so the callee's write through
; it was elided while a thread wrote s.b through g. The object is what must be
; asked about.
;
; @published: s is stored to @g, so helper_pub's write stays instrumented.
; @local (positive twin): s is never captured, so helper_loc's write is elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.S = type { i32, i32 }
@g = global ptr null, align 8

define internal void @helper_pub(ptr nocapture %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}
define internal void @helper_loc(ptr nocapture %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}

define void @published() sanitize_thread {
  %s = alloca %struct.S, align 4
  store ptr %s, ptr @g, align 8
  %b = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  call void @helper_pub(ptr nocapture %b)
  ret void
}

define void @local() sanitize_thread {
  %s = alloca %struct.S, align 4
  %b = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  call void @helper_loc(ptr nocapture %b)
  ret void
}

; CHECK-LABEL: define internal void @helper_pub(
; CHECK: call void @__tsan_write4(ptr %p)
; CHECK-LABEL: define internal void @helper_loc(
; CHECK-NOT: call void @__tsan_write4
; CHECK: ret void
