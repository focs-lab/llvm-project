; Control for single-threaded-returns-twice.ll (shape 30): the same setjmp in a
; main that never starts a thread. A longjmp can only return to a point that
; still runs on the one thread, so the store after the setjmp stays elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -S | FileCheck %s

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

@jb = global [200 x i8] zeroinitializer, align 16
@g = global i32 0, align 4
@phase = global i32 0, align 4

declare i32 @_setjmp(ptr) returns_twice
declare void @longjmp(ptr, i32) noreturn


define i32 @main() sanitize_thread {
; CHECK-LABEL: @main
; CHECK:       @_setjmp(ptr @jb)
; CHECK-NOT:   call void @__tsan_write4(ptr @g)
; CHECK:       ret i32 0
entry:
  %r = call i32 @_setjmp(ptr @jb) returns_twice
  br label %again

again:
  store i32 2, ptr @g, align 4
  %p = load i32, ptr @phase, align 4
  %first = icmp eq i32 %p, 0
  br i1 %first, label %jump, label %done

jump:
  store i32 1, ptr @phase, align 4
  call void @longjmp(ptr @jb, i32 1)
  unreachable

done:
  ret i32 0
}
