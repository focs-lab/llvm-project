; Shape 35: a store through a pointer loaded from a slot whose contents the
; function never saw published nothing. @callers passes a local array whose
; slot holds @gp; @unseen stores &local through that slot, so local escapes
; through gp, yet its write was elided while a thread wrote it through gp. A
; slot with no known pointees may hold any pointer, so the stored object
; escapes.
;
; @unseen: the slot's contents come from the caller; the write to local stays.
; @seen (positive twin): local's address is stored into a local slot directly,
; not through a loaded pointer; local stays local and its write is elided.
; (A store through any loaded pointer now publishes the stored object, since
; a slot's recorded pointees do not bound what it holds; @seen used to store
; through a slot the function had filled itself and expected the write to be
; elided.)

; The integer-copy closure (-tsan-ea-integer-copies-escape, on by default) also
; escapes memory whose loaded integers are passed to a call, returned or
; stored. This test's controls do that with plain data, and it checks another
; rule, so it runs with the closure off; the closure has its own test
; (escape-loaded-contents.ll).
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-integer-copies-escape=false -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@gp = global ptr null, align 8
declare void @sink(i32)

define internal void @unseen(ptr %a) sanitize_thread {
  %local = alloca i32, align 4
  %slot = load ptr, ptr %a, align 8
  store ptr %local, ptr %slot, align 8
  store i32 1, ptr %local, align 4
  %v = load i32, ptr %local, align 4
  call void @sink(i32 %v)
  ret void
}

define internal void @seen() sanitize_thread {
  %local = alloca i32, align 4
  %buf = alloca ptr, align 8
  %cell = alloca ptr, align 8
  store ptr %buf, ptr %cell, align 8
  store ptr %local, ptr %buf, align 8
  store i32 1, ptr %local, align 4
  %v = load i32, ptr %local, align 4
  call void @sink(i32 %v)
  ret void
}

define void @callers() sanitize_thread {
  %arr = alloca ptr, align 8
  store ptr @gp, ptr %arr, align 8
  call void @unseen(ptr %arr)
  call void @seen()
  ret void
}

; CHECK-LABEL: define internal void @unseen(
; CHECK: call void @__tsan_write4(ptr %local)
; CHECK-LABEL: define internal void @seen(
; CHECK-NOT: call void @__tsan_write4(ptr %local)
; CHECK: ret void
