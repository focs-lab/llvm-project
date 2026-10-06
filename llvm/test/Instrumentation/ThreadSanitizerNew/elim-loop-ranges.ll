; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-loop-ranges -S | FileCheck %s
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -S | FileCheck %s --check-prefix=OFF
; RUN: opt < %s -passes=tsan -tsan-de-loop-ranges -S | FileCheck %s --check-prefix=OFF

; -tsan-de-loop-ranges checks a contiguous stream of a sync-free counted
; innermost loop with one __tsan_*_range_all call on each exit edge, covering
; exactly the bytes the executed iterations touched. Each loop that keeps its
; per-iteration check differs from @fill in one thing. Without dominance-based
; elimination the flag changes nothing (third RUN).

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @opaque()
declare i32 @pthread_mutex_unlock(ptr)

; a[i] = 0 for i < n: one range on the exit edge, from a to the last element
; written plus its 4 bytes.
define void @fill(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @fill
; CHECK:       body:
; CHECK-NOT:     call void @__tsan_write
; CHECK:         br i1
; CHECK:       [[EXIT:[a-z._0-9]+]]:
; CHECK:         [[HI:%.*]] = getelementptr i8, ptr %p, i64 4
; CHECK:         [[HIV:%.*]] = ptrtoint ptr [[HI]] to i64
; CHECK:         [[LOV:%.*]] = ptrtoint ptr %a to i64
; CHECK:         [[LEN:%.*]] = sub i64 [[HIV]], [[LOV]]
; CHECK:         call void @__tsan_write_range_all(ptr %a, i64 [[LEN]])
; OFF-LABEL:   @fill
; OFF:           call void @__tsan_write4(ptr %p)
; OFF-NOT:       call void @__tsan_write_range_all
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; Reads too.
define i32 @sum(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @sum
; CHECK:       body:
; CHECK-NOT:     call void @__tsan_read
; CHECK:         br i1
; CHECK:         call void @__tsan_read_range_all(ptr %a, i64
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %s = phi i32 [ 0, %ph ], [ %s.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  %v = load i32, ptr %p, align 4
  %s.next = add i32 %s, %v
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  %r = phi i32 [ 0, %entry ], [ %s.next, %body ]
  ret i32 %r
}

; A vectorized loop: two 16-byte stores per iteration, 32 bytes apart from one
; iteration to the next -- one stream, one range.
define void @vector_pair(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @vector_pair
; CHECK:       body:
; CHECK-NOT:     call void @__tsan_write16
; CHECK:         br i1
; CHECK:         getelementptr i8, ptr %p, i64 32
; CHECK:         call void @__tsan_write_range_all(ptr %a, i64
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %p = getelementptr inbounds i8, ptr %a, i64 %i
  %q = getelementptr inbounds i8, ptr %p, i64 16
  store <4 x i32> zeroinitializer, ptr %p, align 4
  store <4 x i32> zeroinitializer, ptr %q, align 4
  %i.next = add nuw nsw i64 %i, 32
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; Walking down: the range runs from the last element written up to the first.
define void @fill_down(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @fill_down
; CHECK:       body:
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         br i1
; CHECK:         [[HI:%.*]] = getelementptr i8, ptr [[START:%.*]], i64 4
; CHECK:         ptrtoint ptr [[HI]] to i64
; CHECK:         call void @__tsan_write_range_all(ptr %p, i64
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ %n, %ph ], [ %i.next, %body ]
  %i.next = add nsw i64 %i, -1
  %p = getelementptr inbounds i32, ptr %a, i64 %i.next
  store i32 0, ptr %p, align 4
  %c = icmp sgt i64 %i.next, 0
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; Two ways out, the store before both: each exit edge gets the range of the
; iterations that ran.
define void @two_exits_after_store(ptr %a, ptr %b, i64 %n) sanitize_thread {
; CHECK-LABEL: @two_exits_after_store
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         call void @__tsan_write_range_all(ptr %a, i64
; CHECK:         call void @__tsan_write_range_all(ptr %a, i64
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %latch ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %bi = getelementptr inbounds i8, ptr %b, i64 %i
  %stop = load i8, ptr %bi, align 1
  %t = icmp eq i8 %stop, 0
  br i1 %t, label %early, label %latch
latch:
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
early:
  ret void
exit:
  ret void
}

; The early exit comes before the store: in the iteration that leaves, the
; store does not run, and a range to the last address would include bytes
; nobody touched. The per-iteration check stays.
define void @early_exit_before_store(ptr %a, ptr %b, i64 %n) sanitize_thread {
; CHECK-LABEL: @early_exit_before_store
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NOT:     __tsan_write_range_all(ptr %a
; CHECK:         ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %latch ]
  %bi = getelementptr inbounds i8, ptr %b, i64 %i
  %stop = load i8, ptr %bi, align 1
  %t = icmp eq i8 %stop, 0
  br i1 %t, label %early, label %latch
latch:
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
early:
  ret void
exit:
  ret void
}

; A call in the body may synchronize.
define void @call_in_body(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @call_in_body
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NOT:     __tsan_write_range_all
; CHECK:         ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  call void @opaque()
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; A release in the body: the stores after it are in a later epoch.
define void @unlock_in_body(ptr %a, ptr %m, i64 %n) sanitize_thread {
; CHECK-LABEL: @unlock_in_body
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NOT:     __tsan_write_range_all
; CHECK:         ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; a[2i]: every other element, a gap in each step.
define void @stride_gap(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @stride_gap
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NOT:     __tsan_write_range_all
; CHECK:         ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %j = shl nuw nsw i64 %i, 1
  %p = getelementptr inbounds i32, ptr %a, i64 %j
  store i32 0, ptr %p, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; Not counted: it ends at a zero in the data, which scalar evolution cannot
; tell.
define void @uncounted(ptr %a, ptr %b) sanitize_thread {
; CHECK-LABEL: @uncounted
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NOT:     __tsan_write_range_all
; CHECK:         ret void
entry:
  br label %body
body:
  %i = phi i64 [ 0, %entry ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %bi = getelementptr inbounds i8, ptr %b, i64 %i
  %v = load i8, ptr %bi, align 1
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp ne i8 %v, 0
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; The store is the cover a removed load relies on (dominance): its check must
; stay where it is.
define i32 @store_covers_load(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @store_covers_load
; CHECK:         call void @__tsan_write4_keep(ptr %p)
; CHECK-NOT:     __tsan_write_range_all
; CHECK:         ret i32
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %s = phi i32 [ 0, %ph ], [ %s.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 7, ptr %p, align 4
  %v = load i32, ptr %p, align 4
  %s.next = add i32 %s, %v
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  %r = phi i32 [ 0, %entry ], [ %s.next, %body ]
  ret i32 %r
}

; A switch with two cases to one exit and a third to another: every way out
; passes a range call (at the top of each exit block, entered from the loop
; alone), none leaves unchecked.
define void @switch_exits(ptr %a, ptr %b, i64 %n) sanitize_thread {
; CHECK-LABEL: @switch_exits
; CHECK-NOT:     call void @__tsan_write4
; CHECK-COUNT-3: call void @__tsan_write_range_all(ptr %a, i64
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %latch ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %bi = getelementptr inbounds i8, ptr %b, i64 %i
  %v = load i8, ptr %bi, align 1
  switch i8 %v, label %latch [ i8 7, label %out
                               i8 50, label %out
                               i8 99, label %out2 ]
latch:
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
out:
  ret void
out2:
  ret void
exit:
  ret void
}

; Two exiting blocks share one exit block, which the guard enters too: the
; loop gets a dedicated exit and one range call there.
define void @shared_exit(ptr %a, ptr %b, i64 %n) sanitize_thread {
; CHECK-LABEL: @shared_exit
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         call void @__tsan_write_range_all(ptr %a, i64
; CHECK-NOT:     call void @__tsan_write_range_all(ptr %a
; CHECK:         ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %latch ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %bi = getelementptr inbounds i8, ptr %b, i64 %i
  %v = load i8, ptr %bi, align 1
  %t = icmp eq i8 %v, 0
  br i1 %t, label %exit, label %latch
latch:
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; A function whose accesses TSan does not check gets no range call either.
define void @not_sanitized(ptr %a, i64 %n) {
; CHECK-LABEL: @not_sanitized
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; A leaf whose only check becomes a range still gets its entry/exit hooks: a
; race the range finds is reported in this frame, not in the caller's.
define void @leaf_only_range(ptr %a, i64 %n) sanitize_thread {
; CHECK-LABEL: @leaf_only_range
; CHECK:         call void @__tsan_func_entry
; CHECK:         call void @__tsan_write_range_all(ptr %a, i64
; CHECK:         call void @__tsan_func_exit
; CHECK:         ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}
