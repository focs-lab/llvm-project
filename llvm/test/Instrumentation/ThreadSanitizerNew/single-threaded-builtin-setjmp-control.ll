; Control for single-threaded-builtin-setjmp.ll (shape 43): the same
; __builtin_setjmp in a main that never starts a thread; the store after it
; stays elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -S | FileCheck %s

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

@jb = global [200 x i8] zeroinitializer, align 16
@g = global i32 0, align 4
@phase = global i32 0, align 4

declare i32 @llvm.eh.sjlj.setjmp(ptr)
declare void @llvm.eh.sjlj.longjmp(ptr) noreturn


define i32 @main() sanitize_thread {
; CHECK-LABEL: @main
; CHECK:       @llvm.eh.sjlj.setjmp(ptr @jb)
; CHECK-NOT:   call void @__tsan_write4(ptr @g)
; CHECK:       ret i32 0
entry:
  %r = call i32 @llvm.eh.sjlj.setjmp(ptr @jb)
  br label %again

again:
  store i32 2, ptr @g, align 4
  %p = load i32, ptr @phase, align 4
  %first = icmp eq i32 %p, 0
  br i1 %first, label %jump, label %done

jump:
  store i32 1, ptr @phase, align 4
  call void @llvm.eh.sjlj.longjmp(ptr @jb)
  unreachable

done:
  ret i32 0
}
