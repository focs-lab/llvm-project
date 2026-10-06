; Shape 45: a pointer loaded through a select or phi of addresses, or an
; integer loaded and cast back to a pointer, is a loaded pointer. The object
; walk dropped the flag on those paths, so `**(c ? &x->p : &y->p) = 1` was
; judged as a write to x and y themselves -- fresh, unescaped blocks -- and
; elided, although it writes what x->p or y->p holds: @counter, stored by
; @init, which the caller never saw.
;
; Negatives (the write stays): select, phi, inttoptr, and a select between two
; fields of one block, one seen and one filled by a callee.
; Positive twin: @select_direct writes the selected block itself, with no
; load in between; x and y stay local and the write is elided. (A twin that
; loads a pointer the function stored itself no longer exists: a pointer
; loaded from memory now always counts as escaped.)

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.two = type { ptr, ptr }

@counter = global i32 0, align 4
declare noalias ptr @malloc(i64)

define internal void @init(ptr %b) {
  store ptr @counter, ptr %b, align 8
  ret void
}

define internal void @init_b(ptr %b) {
  %f = getelementptr inbounds %struct.two, ptr %b, i64 0, i32 1
  store ptr @counter, ptr %f, align 8
  ret void
}

define internal void @init_int(ptr %r) {
  store i64 ptrtoint (ptr @counter to i64), ptr %r, align 8
  ret void
}

; CHECK-LABEL: @select_unseen(
; CHECK: call void @__tsan_write4(ptr %p)
define void @select_unseen(i1 %c) sanitize_thread {
  %x = call ptr @malloc(i64 8)
  %y = call ptr @malloc(i64 8)
  call void @init(ptr %x)
  call void @init(ptr %y)
  %s = select i1 %c, ptr %x, ptr %y
  %p = load ptr, ptr %s, align 8
  store i32 1, ptr %p, align 4
  ret void
}

; CHECK-LABEL: @select_direct(
; CHECK-NOT: call void @__tsan_write4
; CHECK: ret void
define void @select_direct(i1 %c) sanitize_thread {
  %x = call ptr @malloc(i64 8)
  %y = call ptr @malloc(i64 8)
  call void @init(ptr %x)
  call void @init(ptr %y)
  %s = select i1 %c, ptr %x, ptr %y
  store i32 1, ptr %s, align 4
  ret void
}

; CHECK-LABEL: @phi_unseen(
; CHECK: call void @__tsan_write4(ptr %p)
define void @phi_unseen(i1 %c) sanitize_thread {
entry:
  %x = call ptr @malloc(i64 8)
  %y = call ptr @malloc(i64 8)
  call void @init(ptr %x)
  call void @init(ptr %y)
  br i1 %c, label %a, label %b
a:
  br label %j
b:
  br label %j
j:
  %s = phi ptr [ %x, %a ], [ %y, %b ]
  %p = load ptr, ptr %s, align 8
  store i32 1, ptr %p, align 4
  ret void
}

; CHECK-LABEL: @inttoptr_unseen(
; CHECK: call void @__tsan_write4(ptr %p)
define void @inttoptr_unseen() sanitize_thread {
  %r = call ptr @malloc(i64 8)
  call void @init_int(ptr %r)
  %a = load i64, ptr %r, align 8
  %p = inttoptr i64 %a to ptr
  store i32 1, ptr %p, align 4
  ret void
}

; x->a holds a local the function stored itself; x->b was filled by @init_b.
; The select reaches x twice, through field a and through field b.
; CHECK-LABEL: @two_fields(
; CHECK: call void @__tsan_write4(ptr %p)
define void @two_fields(i1 %c) sanitize_thread {
  %l = alloca i32, align 4
  %x = call ptr @malloc(i64 16)
  call void @init_b(ptr %x)
  store ptr %l, ptr %x, align 8
  %fb = getelementptr inbounds %struct.two, ptr %x, i64 0, i32 1
  %s = select i1 %c, ptr %fb, ptr %x
  %p = load ptr, ptr %s, align 8
  store i32 1, ptr %p, align 4
  ret void
}
