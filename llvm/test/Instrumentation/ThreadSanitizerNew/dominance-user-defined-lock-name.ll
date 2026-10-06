; Shape 37: DE classified calls by NAME before looking at whether the callee
; has a body. The name table includes plain names (lock, unlock, acquire_lock,
; ...) that a program may define itself; a lock() built on a condition
; variable releases its internal mutex, and taking it for a pure acquire let
; dominance cross that release and drop the check on the second write.
;
; @writer_user: calls the program's own @lock, whose body releases @m: both
; writes to @x stay instrumented.
; @writer_generic: calls a declared acquire_lock -- a plain name another unit
; may define as such a lock -- which no longer counts as an acquire: both
; writes stay.
; @writer_decl (positive twin): calls pthread_mutex_lock, a reserved name the
; table still describes: dominance crosses it and the second write is elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@m = global [40 x i8] zeroinitializer, align 8

declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare void @acquire_lock()
@m2 = global [40 x i8] zeroinitializer, align 8

define void @lock() {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret void
}

define void @writer_user() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @lock()
  store i32 2, ptr @x, align 4
  ret void
}

define void @writer_generic() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @acquire_lock()
  store i32 2, ptr @x, align 4
  ret void
}

define void @writer_decl() sanitize_thread {
  store i32 1, ptr @x, align 4
  %l = call i32 @pthread_mutex_lock(ptr @m2)
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: define void @writer_user(
; CHECK: call void @__tsan_write4(ptr @x)
; CHECK: {{call|invoke}} void @lock()
; CHECK: call void @__tsan_write4(ptr @x)
; CHECK-LABEL: define void @writer_generic(
; CHECK: call void @__tsan_write4(ptr @x)
; CHECK: {{call|invoke}} void @acquire_lock()
; CHECK: call void @__tsan_write4(ptr @x)
; CHECK-LABEL: define void @writer_decl(
; CHECK: call void @__tsan_write4_keep(ptr @x)
; CHECK: {{call|invoke}} i32 @pthread_mutex_lock(
; CHECK-NOT: call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK: ret void
