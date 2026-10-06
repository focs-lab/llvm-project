; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-postdom -S | FileCheck %s
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -S | FileCheck %s

; Post-dominance removes an access and relies on one that runs later. When a
; loop lies between them, the later one may run in the next iteration, where
; the same SSA pointer holds a different address: the removed access's bytes
; are then never checked. The release in each loop body keeps dominance from
; removing the second store, so only post-dominance is exercised.
; (Soundness shape 25.)

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare i32 @pthread_mutex_unlock(ptr)

; The header store post-dominates the body store, but through the back edge,
; with %p advanced: the body store must stay.
define void @phi_pointer_cover_in_next_iteration(ptr %base, i64 %n, ptr %m) sanitize_thread {
; CHECK-LABEL: @phi_pointer_cover_in_next_iteration
; CHECK:       header:
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:       body:
; CHECK:         @pthread_mutex_unlock
; CHECK:       r.noexc:
; CHECK-NEXT:    call void @__tsan_write4(ptr %p)
; CHECK-NEXT:    store i32 2, ptr %p
entry:
  br label %header
header:
  %i = phi i64 [ 0, %entry ], [ %i.next, %body ]
  %p = phi ptr [ %base, %entry ], [ %p.next, %body ]
  store i32 1, ptr %p, align 4
  %c = icmp ult i64 %i, %n
  br i1 %c, label %body, label %exit
body:
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  store i32 2, ptr %p, align 4
  %p.next = getelementptr inbounds i32, ptr %p, i64 1
  %i.next = add nuw i64 %i, 1
  br label %header
exit:
  ret void
}

; The same with the pointer recomputed in the header from a loop-carried index:
; the two pointers are distinct SSA values that alias analysis would call
; equal within one iteration. The body store must stay.
define void @indexed_pointer_cover_in_next_iteration(ptr %base, i64 %n, ptr %m) sanitize_thread {
; CHECK-LABEL: @indexed_pointer_cover_in_next_iteration
; CHECK:       body:
; CHECK:         @pthread_mutex_unlock
; CHECK:       r.noexc:
; CHECK:         call void @__tsan_write4(ptr %q)
; CHECK-NEXT:    store i32 2, ptr %q
entry:
  br label %header
header:
  %i = phi i64 [ 0, %entry ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %base, i64 %i
  store i32 1, ptr %p, align 4
  %c = icmp ult i64 %i, %n
  br i1 %c, label %body, label %exit
body:
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  %q = getelementptr inbounds i32, ptr %base, i64 %i
  store i32 2, ptr %q, align 4
  %i.next = add nuw i64 %i, 1
  br label %header
exit:
  ret void
}

; Positive control for the first test, differing only in the pointer: it is
; loop-invariant, so the next iteration's store checks the same bytes and the
; body store is still removed.
define void @invariant_pointer_cover_in_next_iteration(ptr %base, i64 %n, ptr %m) sanitize_thread {
; CHECK-LABEL: @invariant_pointer_cover_in_next_iteration
; CHECK:       header:
; CHECK:         call void @__tsan_write4_keep(ptr %base)
; CHECK:       body:
; CHECK:         @pthread_mutex_unlock
; CHECK:       r.noexc:
; CHECK-NEXT:    store i32 2, ptr %base
entry:
  br label %header
header:
  %i = phi i64 [ 0, %entry ], [ %i.next, %body ]
  store i32 1, ptr %base, align 4
  %c = icmp ult i64 %i, %n
  br i1 %c, label %body, label %exit
body:
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  store i32 2, ptr %base, align 4
  %i.next = add nuw i64 %i, 1
  br label %header
exit:
  ret void
}

; Positive control with the loop-carried pointer: the cover runs later in the
; same iteration, so no back edge lies between them and the earlier store is
; removed. The release between them keeps dominance out of it.
; (-tsan-handle-cxx-exceptions turns the unlock into an invoke, so the code
; after it lands in %r.noexc.)
define void @phi_pointer_cover_in_same_iteration(ptr %base, i64 %n, ptr %m) sanitize_thread {
; CHECK-LABEL: @phi_pointer_cover_in_same_iteration
; CHECK:       body:
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         store i32 1, ptr %p
; CHECK:         @pthread_mutex_unlock
; CHECK:       r.noexc:
; CHECK-NEXT:    call void @__tsan_write4_keep(ptr %p)
; CHECK-NEXT:    store i32 2, ptr %p
entry:
  br label %body
body:
  %i = phi i64 [ 0, %entry ], [ %i.next, %body ]
  %p = phi ptr [ %base, %entry ], [ %p.next, %body ]
  store i32 1, ptr %p, align 4
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  store i32 2, ptr %p, align 4
  %p.next = getelementptr inbounds i32, ptr %p, i64 1
  %i.next = add nuw i64 %i, 1
  %c = icmp ult i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}
