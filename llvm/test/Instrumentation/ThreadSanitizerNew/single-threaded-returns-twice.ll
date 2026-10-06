; A longjmp returns to a setjmp in main after pthread_create, so the blocks
; after the setjmp run again beside the new thread. They were classified as
; main's single-threaded prefix because the CFG has no edge for the second
; return (shape 30). The control, single-threaded-returns-twice-control.ll,
; has the same setjmp and no thread creation, and keeps its prefix.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -S | FileCheck %s

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

@jb = global [200 x i8] zeroinitializer, align 16
@g = global i32 0, align 4
@phase = global i32 0, align 4
@t = global i64 0, align 8

declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @_setjmp(ptr) returns_twice
declare void @longjmp(ptr, i32) noreturn

define internal ptr @body(ptr %a) sanitize_thread {
  store i32 1, ptr @g, align 4
  ret ptr null
}

define i32 @main() sanitize_thread {
; CHECK-LABEL: @main
; CHECK:       @_setjmp(ptr @jb)
; CHECK:       call void @__tsan_write4(ptr @g)
; CHECK-NEXT:  store i32 2, ptr @g
entry:
  %r = call i32 @_setjmp(ptr @jb) returns_twice
  br label %again

again:
  store i32 2, ptr @g, align 4
  %p = load i32, ptr @phase, align 4
  %first = icmp eq i32 %p, 0
  br i1 %first, label %spawn, label %done

spawn:
  store i32 1, ptr @phase, align 4
  %c = call i32 @pthread_create(ptr @t, ptr null, ptr @body, ptr null)
  call void @longjmp(ptr @jb, i32 1)
  unreachable

done:
  ret i32 0
}
