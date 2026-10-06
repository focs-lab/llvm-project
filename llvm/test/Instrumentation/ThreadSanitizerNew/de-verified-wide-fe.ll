; -tsan-de-verified-wide together with -tsan-inline-func-entry-exit (integrate/p3-0926, batch 4's FE+VW arms). The
; inline entry is emitted last but placed first: after the entry block's allocas, which stay static, and before any
; instrumentation, so its event precedes every access event and a miss call reports into the frame it pushed. The
; loop keeps its wide inline test, and the inline exit comes after the loop, before the return.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-de-verified-wide -tsan-inline-func-entry-exit -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
declare void @use(ptr) nounwind

; CHECK-LABEL: define void @lc_fe(
; CHECK:       entry:
; CHECK-NEXT:    %buf = alloca i32, align 4
; CHECK-NEXT:    call ptr @llvm.returnaddress(i32 0)
; CHECK-NOT:     _miss2
; CHECK:         store atomic volatile i64 %tsan.tpos.next,
; CHECK-NOT:     _miss2
; CHECK:       loop:
; CHECK-NOT:     call void @__tsan_write4(ptr @x)
; CHECK:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; CHECK:         store i32 %i, ptr @x
; CHECK:       exit:
; CHECK:         store volatile i64 2, ptr
; CHECK:         ret void
define void @lc_fe(i32 %n) sanitize_thread {
entry:
  %buf = alloca i32, align 4
  call void @use(ptr %buf)
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr @x, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}
