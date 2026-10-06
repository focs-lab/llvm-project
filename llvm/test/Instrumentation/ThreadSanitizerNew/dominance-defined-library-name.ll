; Shape 40: DE read a call off the library sync-free table by NAME even when
; the program defines the function itself. A program's own strlen that takes
; and releases a mutex was treated as sync-free, dominance crossed it, and the
; second write lost its check although another thread takes the mutex in
; between. A definition is classified by its body; one the linker may replace
; (weak) by neither its name nor its body.
;
; @writer_own_strlen: calls the program's strlen, whose body locks: both writes stay.
; @writer_weak: calls a weak definition whose body is empty: both writes stay.
; @writer_strnlen (positive twin): calls a declared strnlen from the table:
; dominance crosses it and the second write is elided.
; @writer_strong (positive twin): calls a strong empty definition: sync-free,
; the second write is elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@m = global [40 x i8] zeroinitializer, align 8

declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i64 @strnlen(ptr, i64)

define i64 @strlen(ptr %s) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret i64 0
}
define weak void @helper_weak() willreturn nosync {
  ret void
}
define void @helper_strong() {
  ret void
}

define void @writer_own_strlen(ptr %s) sanitize_thread {
  store i32 1, ptr @x, align 4
  %n = call i64 @strlen(ptr %s)
  store i32 2, ptr @x, align 4
  ret void
}
define void @writer_weak() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @helper_weak()
  store i32 2, ptr @x, align 4
  ret void
}
define void @writer_strnlen(ptr %s) sanitize_thread {
  store i32 1, ptr @x, align 4
  %n = call i64 @strnlen(ptr %s, i64 8)
  store i32 2, ptr @x, align 4
  ret void
}
define void @writer_strong() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @helper_strong()
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: define void @writer_own_strlen(
; CHECK: call void @__tsan_write4(ptr @x)
; CHECK: {{call|invoke}} i64 @strlen(
; CHECK: call void @__tsan_write4(ptr @x)
; CHECK-LABEL: define void @writer_weak(
; CHECK: call void @__tsan_write4(ptr @x)
; CHECK: {{call|invoke}} void @helper_weak(
; CHECK: call void @__tsan_write4(ptr @x)
; CHECK-LABEL: define void @writer_strnlen(
; CHECK: call void @__tsan_write4_keep(ptr @x)
; CHECK: {{call|invoke}} i64 @strnlen(
; CHECK-NOT: call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK-LABEL: define void @writer_strong(
; CHECK: call void @__tsan_write4_keep(ptr @x)
; CHECK: {{call|invoke}} void @helper_strong(
; CHECK-NOT: call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK: ret void
