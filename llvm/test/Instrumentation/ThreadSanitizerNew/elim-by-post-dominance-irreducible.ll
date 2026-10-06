; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-postdom -S | FileCheck %s
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -S | FileCheck %s

; Post-dominance removes an access and relies on a later one, which must
; therefore be reached. A loop between them may not end; LoopInfo answers for
; natural loops, but a cycle with two entries is not one. The unlock keeps
; dominance out, and the wider later store could not be covered by the
; earlier one anyway. (Soundness shape 29.)

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare i32 @pthread_mutex_unlock(ptr)

; A counted loop with two entries (E1 and E2): the first store stays.
define void @irreducible_counted(ptr %p, ptr %m, i1 %c0, i64 %n) sanitize_thread {
; CHECK-LABEL: @irreducible_counted
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NEXT:    store i32 1, ptr %p
entry:
  store i32 1, ptr %p, align 8
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  br i1 %c0, label %E1, label %E2
E1:
  %i1 = phi i64 [ 0, %entry ], [ %i2.next, %E2 ]
  %i1.next = add nuw i64 %i1, 1
  %t1 = icmp ult i64 %i1.next, %n
  br i1 %t1, label %E2, label %X
E2:
  %i2 = phi i64 [ 0, %entry ], [ %i1.next, %E1 ]
  %i2.next = add nuw i64 %i2, 1
  %t2 = icmp ult i64 %i2.next, %n
  br i1 %t2, label %E1, label %X
X:
  store i64 2, ptr %p, align 8
  ret void
}

; Positive twin: the same counted loop with one entry. Its trip count is
; computable, so it ends, and the first store is covered by the second.
define void @reducible_counted(ptr %p, ptr %m, i64 %n) sanitize_thread {
; CHECK-LABEL: @reducible_counted
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         store i32 1, ptr %p
; CHECK:       X:
; CHECK-NEXT:    call void @__tsan_write8_keep(ptr %p)
entry:
  store i32 1, ptr %p, align 8
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  br label %E1
E1:
  %i1 = phi i64 [ 0, %entry ], [ %i1.next, %E1 ]
  %i1.next = add nuw i64 %i1, 1
  %t1 = icmp ult i64 %i1.next, %n
  br i1 %t1, label %E1, label %X
X:
  store i64 2, ptr %p, align 8
  ret void
}

; An irreducible cycle elsewhere in the function does not stop a removal
; whose path crosses no cycle.
define void @irreducible_elsewhere(ptr %p, ptr %m, i1 %c0, i64 %n) sanitize_thread {
; CHECK-LABEL: @irreducible_elsewhere
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         store i32 1, ptr %p
; CHECK-NEXT:    {{call|invoke}} i32 @pthread_mutex_unlock
entry:
  store i32 1, ptr %p, align 8
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  store i64 2, ptr %p, align 8
  br i1 %c0, label %E1, label %E2
E1:
  %i1 = phi i64 [ 0, %entry ], [ %i2.next, %E2 ]
  %i1.next = add nuw i64 %i1, 1
  %t1 = icmp ult i64 %i1.next, %n
  br i1 %t1, label %E2, label %X
E2:
  %i2 = phi i64 [ 0, %entry ], [ %i1.next, %E1 ]
  %i2.next = add nuw i64 %i2, 1
  %t2 = icmp ult i64 %i2.next, %n
  br i1 %t2, label %E1, label %X
X:
  ret void
}

; A counted natural loop on the path still ends, even in a function that has
; a cycle with two entries elsewhere (after the cover).
define void @irreducible_elsewhere_counted_loop_between(ptr %p, ptr %m, i1 %c0, i64 %n) sanitize_thread {
; CHECK-LABEL: @irreducible_elsewhere_counted_loop_between
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         store i32 1, ptr %p
; CHECK:       X:
; CHECK-NEXT:    call void @__tsan_write8_keep(ptr %p)
entry:
  store i32 1, ptr %p, align 8
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  br label %L
L:
  %i = phi i64 [ 0, %entry ], [ %i.next, %L ]
  %i.next = add nuw i64 %i, 1
  %t = icmp ult i64 %i.next, %n
  br i1 %t, label %L, label %X
X:
  store i64 2, ptr %p, align 8
  br i1 %c0, label %E1, label %E2
E1:
  %j1 = phi i64 [ 0, %X ], [ %j2.next, %E2 ]
  %j1.next = add nuw i64 %j1, 1
  %u1 = icmp ult i64 %j1.next, %n
  br i1 %u1, label %E2, label %Y
E2:
  %j2 = phi i64 [ 0, %X ], [ %j1.next, %E1 ]
  %j2.next = add nuw i64 %j2, 1
  %u2 = icmp ult i64 %j2.next, %n
  br i1 %u2, label %E1, label %Y
Y:
  ret void
}
