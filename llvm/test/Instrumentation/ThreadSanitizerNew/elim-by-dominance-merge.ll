; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-merge -S | FileCheck %s
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -S | FileCheck %s --check-prefix=OFF
; RUN: opt < %s -passes=tsan -tsan-de-merge -S | FileCheck %s --check-prefix=OFF
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-merge -tsan-compound-read-before-write -S | FileCheck %s --check-prefix=COMPOUND

; Without dominance-based elimination the flag changes nothing (third RUN).
; -tsan-de-merge checks adjacent accesses of one kind in one block with a
; single wider call, when that call checks exactly their bytes, in one
; granule, at a point with nothing synchronizing in between. Each test that
; keeps the calls apart differs from @merge_two_stores in one thing.

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare i32 @pthread_mutex_unlock(ptr)
declare void @opaque()
declare void @nosync_may_not_return() nosync nounwind
declare void @nosync_returns() nosync nounwind willreturn memory(none)

; Two adjacent i32 stores, the first 8-aligned: one __tsan_write8.
define void @merge_two_stores(ptr %p) sanitize_thread {
; CHECK-LABEL: @merge_two_stores
; CHECK:         call void @__tsan_write8_merged(ptr %p)
; CHECK-NEXT:    store i32 1, ptr %p
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
; OFF-LABEL:   @merge_two_stores
; OFF:           call void @__tsan_write4(ptr %p)
; OFF:           call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  store i32 2, ptr %b, align 4
  ret void
}

; Reads too, and the call sits at the first access even when it is the upper
; half: the widened call checks from the lower offset.
define i32 @merge_two_loads_upper_first(ptr %p) sanitize_thread {
; CHECK-LABEL: @merge_two_loads_upper_first
; CHECK:         [[LO:%.*]] = getelementptr i8, ptr %p, i64 8
; CHECK-NEXT:    call void @__tsan_read8_merged(ptr [[LO]])
; CHECK-NEXT:    %x = load i32, ptr %b
; CHECK-NOT:     call void @__tsan_read
; CHECK:         ret i32
  %a = getelementptr inbounds i8, ptr %p, i64 8
  %b = getelementptr inbounds i8, ptr %p, i64 12
  %x = load i32, ptr %b, align 4
  %y = load i32, ptr %a, align 8
  %s = add i32 %x, %y
  ret i32 %s
}

; Four i16 stores become one __tsan_write8.
define void @merge_four(ptr %p) sanitize_thread {
; CHECK-LABEL: @merge_four
; CHECK:         call void @__tsan_write8_merged(ptr %p)
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
  %b = getelementptr inbounds i8, ptr %p, i64 2
  %c = getelementptr inbounds i8, ptr %p, i64 4
  %d = getelementptr inbounds i8, ptr %p, i64 6
  store i16 1, ptr %p, align 8
  store i16 2, ptr %b, align 2
  store i16 3, ptr %c, align 4
  store i16 4, ptr %d, align 2
  ret void
}

; A gap between them (bytes 2 and 3): the 8-byte call would check bytes
; nobody accessed.
define void @gap(ptr %p) sanitize_thread {
; CHECK-LABEL: @gap
; CHECK:         call void @__tsan_write2(ptr %p)
; CHECK:         call void @__tsan_write4(ptr %c)
  %c = getelementptr inbounds i8, ptr %p, i64 4
  store i16 1, ptr %p, align 8
  store i32 2, ptr %c, align 4
  ret void
}

; Positive: an instruction that is not an access between them changes nothing.
define void @arith_between(ptr %p, i32 %x) sanitize_thread {
; CHECK-LABEL: @arith_between
; CHECK:         call void @__tsan_write8_merged(ptr %p)
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  %y = mul i32 %x, 3
  store i32 %y, ptr %b, align 4
  ret void
}

; Positive: the leader is itself the cover of a later store to its bytes,
; which dominance removes; widening the leader in place keeps that cover.
define void @leader_is_a_cover(ptr %p) sanitize_thread {
; CHECK-LABEL: @leader_is_a_cover
; CHECK:         call void @__tsan_write8_merged(ptr %p)
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  store i32 2, ptr %b, align 4
  store i32 3, ptr %p, align 8
  ret void
}

; Trimming: three 2-byte stores make a 6-byte run, which no call checks; the
; group keeps the first two (an aligned 4-byte run) and the third stays.
define void @trimmed(ptr %p) sanitize_thread {
; CHECK-LABEL: @trimmed
; CHECK:         call void @__tsan_write4_merged(ptr %p)
; CHECK:         call void @__tsan_write2(ptr %c)
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
  %b = getelementptr inbounds i8, ptr %p, i64 2
  %c = getelementptr inbounds i8, ptr %p, i64 4
  store i16 1, ptr %p, align 4
  store i16 2, ptr %b, align 2
  store i16 3, ptr %c, align 4
  ret void
}

; A read-modify-write checked as one compound access is not a plain write.
define void @compound_first(ptr %p) sanitize_thread {
; COMPOUND-LABEL: @compound_first
; COMPOUND:        call void @__tsan_read_write4(ptr %p)
; COMPOUND:        call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %p, i64 4
  %v = load i32, ptr %p, align 8
  %w = add i32 %v, 1
  store i32 %w, ptr %p, align 8
  store i32 2, ptr %b, align 4
  ret void
}

; A read and a write: a read cannot stand for a write, nor a write for a read.
define i32 @read_then_write(ptr %p) sanitize_thread {
; CHECK-LABEL: @read_then_write
; CHECK:         call void @__tsan_read4(ptr %p)
; CHECK:         call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %p, i64 4
  %x = load i32, ptr %p, align 8
  store i32 2, ptr %b, align 4
  ret i32 %x
}

; The run is 8 bytes but its start is only known 4-aligned: it may straddle
; two granules (shape 26).
define void @unproven_alignment(ptr %p) sanitize_thread {
; CHECK-LABEL: @unproven_alignment
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:         call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 4
  store i32 2, ptr %b, align 4
  ret void
}

; A release between them: the second store happens in a later epoch.
define void @release_between(ptr %p, ptr %m) sanitize_thread {
; CHECK-LABEL: @release_between
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:         @pthread_mutex_unlock
; CHECK:         call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  store i32 2, ptr %b, align 4
  ret void
}

; An opaque call between them may synchronize.
define void @call_between(ptr %p) sanitize_thread {
; CHECK-LABEL: @call_between
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:         {{call|invoke}} void @opaque()
; CHECK:         call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  call void @opaque()
  store i32 2, ptr %b, align 4
  ret void
}

; A call that cannot synchronize but may not return: then the second store
; never happens and must not be checked.
define void @nosync_call_may_not_return(ptr %p) sanitize_thread {
; CHECK-LABEL: @nosync_call_may_not_return
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:         call void @nosync_may_not_return()
; CHECK:         call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  call void @nosync_may_not_return()
  store i32 2, ptr %b, align 4
  ret void
}

; Positive twin: the same call, known to return.
define void @nosync_call_returns(ptr %p) sanitize_thread {
; CHECK-LABEL: @nosync_call_returns
; CHECK:         call void @__tsan_write8_merged(ptr %p)
; CHECK:         call void @nosync_returns()
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  call void @nosync_returns()
  store i32 2, ptr %b, align 4
  ret void
}

; The second store is on a branch: it may not execute.
define void @conditional(ptr %p, i1 %c) sanitize_thread {
; CHECK-LABEL: @conditional
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:       then:
; CHECK:         call void @__tsan_write4(ptr %b)
entry:
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  br i1 %c, label %then, label %exit
then:
  store i32 2, ptr %b, align 4
  br label %exit
exit:
  ret void
}

; Different bases: nothing proves the two pointers are four bytes apart.
define void @different_base(ptr %p, ptr %q) sanitize_thread {
; CHECK-LABEL: @different_base
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:         call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %q, i64 4
  store i32 1, ptr %p, align 8
  store i32 2, ptr %b, align 4
  ret void
}

; A volatile store keeps its own call.
define void @volatile_second(ptr %p) sanitize_thread {
; CHECK-LABEL: @volatile_second
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:         call void @__tsan_write4(ptr %b)
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %p, align 8
  store volatile i32 2, ptr %b, align 4
  ret void
}

; The second store is the post-dominance cover of an earlier store to the
; same bytes, across a release, and keeps its own call. (Moving that check to
; the leader would be sound too -- nothing synchronizes between them -- but
; this pass does not do it.)
define void @second_is_a_cover(ptr %p, ptr %m) sanitize_thread {
; CHECK-LABEL: @second_is_a_cover
; CHECK:         @pthread_mutex_unlock
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK:         call void @__tsan_write4_keep(ptr %b)
; CHECK:         ret void
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 0, ptr %b, align 4
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  store i32 1, ptr %p, align 8
  store i32 2, ptr %b, align 4
  ret void
}

; Without merging, nothing calls or declares the merged entries.
; OFF-NOT: _merged
