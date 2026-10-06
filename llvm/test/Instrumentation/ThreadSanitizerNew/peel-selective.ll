; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -tsan-use-loop-peeling=true -tsan-peel-selective -S | FileCheck %s
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -tsan-use-loop-peeling=true -S | FileCheck %s --check-prefix=ALL

; -tsan-peel-selective peels a loop only when the peeled iteration can cover
; something: no release or unknown synchronization in the loop, and an access
; at a loop-invariant address that runs in every iteration. Each loop left
; alone differs from @invariant_every_iteration in one thing. Without the flag
; (ALL) every innermost loop with a loop-invariant pointer is peeled, as before.

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0
declare i32 @pthread_mutex_unlock(ptr)

; Peeled: @g is written in every iteration of a sync-free loop.
define void @invariant_every_iteration(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @invariant_every_iteration
; CHECK:         .peel
; ALL-LABEL:   @invariant_every_iteration
; ALL:           .peel
entry:
  br label %body
body:
  %i = phi i64 [ 0, %entry ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  store i32 1, ptr @g, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp ult i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; Not peeled: only loop-varying addresses (today's policy agrees).
define void @variant_only(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @variant_only
; CHECK-NOT:     .peel
; CHECK:         ret void
entry:
  br label %body
body:
  %i = phi i64 [ 0, %entry ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp ult i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; Not peeled: a release in the loop, so the peeled store covers nothing.
; Today's policy peels it anyway.
define void @release_in_loop(ptr %a, ptr %m, i64 %n) sanitize_thread {
; CHECK-LABEL: @release_in_loop
; CHECK-NOT:     .peel
; CHECK:         ret void
; ALL-LABEL:   @release_in_loop
; ALL:           .peel
entry:
  br label %body
body:
  %i = phi i64 [ 0, %entry ], [ %i.next, %body ]
  store i32 1, ptr @g, align 4
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp ult i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; Not peeled: the invariant store is on a conditional path, so the peeled
; iteration may not run it. Today's policy peels it anyway.
define void @invariant_conditional(ptr %a, i64 %n, i1 %c0) sanitize_thread {
; CHECK-LABEL: @invariant_conditional
; CHECK-NOT:     .peel
; CHECK:         ret void
; ALL-LABEL:   @invariant_conditional
; ALL:           .peel
entry:
  br label %body
body:
  %i = phi i64 [ 0, %entry ], [ %i.next, %latch ]
  br i1 %c0, label %then, label %latch
then:
  store i32 1, ptr @g, align 4
  br label %latch
latch:
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp ult i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}
