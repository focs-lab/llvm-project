; Shape 39: a call may store any pointer through a pointer argument it can
; write through. set(&p) repoints p from a local to the global @g, but the
; analysis still recorded p -> loc, so the write through the reloaded p was
; judged by the stale local pointee and elided -- a write to @g that races with
; any thread writing @g. The written object's recorded pointees must escape.
;
; @repointed: set() writes through &p; the write through the reloaded p stays,
; and loc, the stale pointee, escapes: its own write stays too.
; @peeked (positive twin): peek() only reads through &p; loc stays local and
; its write is elided. (The write through the reloaded p is checked in both:
; a pointer loaded from memory now always counts as escaped.)

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4

define internal void @set(ptr %pp) {
  store ptr @g, ptr %pp, align 8
  ret void
}
define internal void @peek(ptr readonly %pp) {
  %v = load ptr, ptr %pp, align 8
  ret void
}

define void @repointed() sanitize_thread {
  %loc = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %loc, ptr %p, align 8
  call void @set(ptr %p)
  %q = load ptr, ptr %p, align 8
  store i32 1, ptr %q, align 4
  store i32 2, ptr %loc, align 4
  ret void
}

define void @peeked() sanitize_thread {
  %loc = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %loc, ptr %p, align 8
  call void @peek(ptr %p)
  %q = load ptr, ptr %p, align 8
  store i32 1, ptr %q, align 4
  store i32 2, ptr %loc, align 4
  ret void
}

; CHECK-LABEL: define void @repointed(
; CHECK: {{call|invoke}} void @set(
; CHECK: call void @__tsan_write4(ptr %q)
; CHECK: call void @__tsan_write4(ptr %loc)
; CHECK-LABEL: define void @peeked(
; CHECK: {{call|invoke}} void @peek(
; CHECK: call void @__tsan_write4(ptr %q)
; CHECK-NOT: call void @__tsan_write4(ptr %loc)
; CHECK: ret void
