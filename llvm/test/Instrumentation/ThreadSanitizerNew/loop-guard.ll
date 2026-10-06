; -tsan-loop-guard: an access whose address is the same in every iteration is
; checked until it has been checked in this run of the loop, and again after
; anything in the loop that may synchronize or after the runtime has dropped
; shadow records. Each access keeps the token of its last check: the loop's
; count of possibly synchronizing instructions (bumped after the opaque call on
; the cold path) and the runtime's __tsan_shadow_generation. Each negative case
; differs from @invariant_load in the one thing that forbids the guard.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-loop-guard -S | FileCheck %s --check-prefix=ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -S | FileCheck %s --check-prefix=OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-loop-guard -tsan-use-active-thread-count -S | FileCheck %s --check-prefix=DYN
; RUN: not opt < %s -passes='module(tsan-module),function(tsan)' -tsan-loop-guard -tsan-loop-guard-unsound-control=bogus -S 2>&1 | FileCheck %s --check-prefix=BAD
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-loop-guard -tsan-loop-guard-skip-sync-every-iteration=false -S | FileCheck %s --check-prefix=EVERY
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-loop-guard -tsan-loop-guard-max-loop=2 -S | FileCheck %s --check-prefix=MAX2
; BAD: Cannot find option named 'bogus'!

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4
@arr = global [64 x i32] zeroinitializer, align 16
@jb = global [200 x i8] zeroinitializer, align 16
@v16 = global <4 x i32> zeroinitializer, align 16
@u8 = global [16 x i8] zeroinitializer, align 16

declare void @opaque() nounwind
declare i32 @_setjmp(ptr) returns_twice
declare i32 @__gxx_personality_v0(...)

; The check runs when the token changed; the opaque call bumps the count.
; ON-LABEL: @invariant_load(
; ON:         phi i64 [ 0, %entry ]
; ON:         load atomic volatile i64, ptr @__tsan_shadow_generation acquire
; ON:         [[STALE:%.*]] = or i1
; ON-NEXT:    br i1 [[STALE]], {{.*}} !prof
; ON:         call void @__tsan_read4(ptr @g)
; ON-NEXT:    br label
; ON:         load i32, ptr @g
; ON:         call void @opaque()
; ON-NEXT:    add i64 %{{.*}}, 1
; ON:         ret void
; OFF-LABEL: @invariant_load(
; OFF-NOT:    __tsan_shadow_generation
; OFF:        call void @__tsan_read4(ptr @g)
; OFF-NEXT:   load i32, ptr @g
; DYN-LABEL: @invariant_load(
; DYN-NOT:    __tsan_shadow_generation
; DYN:        ret void
define void @invariant_load(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %latch ]
  %v = load i32, ptr @g, align 4
  %c = icmp sgt i32 %v, 100
  br i1 %c, label %cold, label %latch
cold:
  call void @opaque()
  br label %latch
latch:
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; The address changes with the induction variable: every iteration is a new
; location, checked unconditionally.
; ON-LABEL: @variant_address(
; ON-NOT:     __tsan_shadow_generation
; ON:         call void @__tsan_read4(ptr %p)
; ON-NEXT:    load i32, ptr %p
; ON:         ret void
define void @variant_address(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %idx = zext i32 %i to i64
  %p = getelementptr inbounds [64 x i32], ptr @arr, i64 0, i64 %idx
  %v = load i32, ptr %p, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; A longjmp may come back into the loop with a stale flag.
; ON-LABEL: @with_setjmp(
; ON-NOT:     __tsan_shadow_generation
; ON:         call void @__tsan_read4(ptr @g)
; ON-NEXT:    load i32, ptr @g
; ON:         ret void
define void @with_setjmp(i32 %k) sanitize_thread {
entry:
  %r = call i32 @_setjmp(ptr @jb)
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr @g, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; An invoke in the loop would need a reset on its unwind edge.
; ON-LABEL: @with_invoke(
; ON-NOT:     __tsan_shadow_generation
; ON:         call void @__tsan_read4(ptr @g)
; ON-NEXT:    load i32, ptr @g
; ON:         ret void
define void @with_invoke(i32 %k) sanitize_thread personality ptr @__gxx_personality_v0 {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %cont ]
  %v = load i32, ptr @g, align 4
  invoke void @opaque() to label %cont unwind label %lpad
cont:
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
lpad:
  %lp = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %lp
exit:
  ret void
}

; (@opaque is nounwind so that the pass keeps it a call; a call that may throw
; becomes an invoke whose unwind path leaves the function.)
; A store with the opaque call on the hot path: the call dominates the latch,
; so it would reset the guard in every iteration and the guard could never
; skip a check. By default such a loop is not guarded; with the limit off it
; is guarded the same way as a load, and its check runs every time.
; ON-LABEL: @invariant_store_sync_every_iteration(
; ON-NOT:     __tsan_shadow_generation
; ON:         call void @__tsan_write4(ptr @g)
; ON-NEXT:    store i32
; ON:         call void @opaque()
; ON:         ret void
; EVERY-LABEL: @invariant_store_sync_every_iteration(
; EVERY:      load atomic volatile i64, ptr @__tsan_shadow_generation acquire
; EVERY:      call void @__tsan_write4(ptr @g)
; EVERY:      call void @opaque()
; EVERY-NEXT: add i64 %{{.*}}, 1
; EVERY:      ret void
define void @invariant_store_sync_every_iteration(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr @g, align 4
  call void @opaque()
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; A 16-byte access spans two shadow granules; the runtime stops at the first
; racing one, so every iteration's check stays (shape 26).
; ON-LABEL: @two_granules(
; ON-NOT:     __tsan_shadow_generation
; ON:         call void @__tsan_read16(ptr @v16)
; ON-NEXT:    load <4 x i32>, ptr @v16
; ON:         ret void
define void @two_granules(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %v = load <4 x i32>, ptr @v16, align 16
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; An unaligned 4-byte access may span two granules: not guarded.
; ON-LABEL: @unaligned(
; ON-NOT:     __tsan_shadow_generation
; ON:         call void @__tsan_unaligned_read4(ptr getelementptr inbounds (i8, ptr @u8, i64 6))
; ON:         ret void
define void @unaligned(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr getelementptr inbounds (i8, ptr @u8, i64 6), align 1
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; The loop-size limit: three checked accesses in the loop (two of them at
; changing addresses; the store goes to another element, as TSan drops a read
; that the same block then writes). A limit of 2 leaves the loop unguarded; the default of 20
; guards the invariant one.
; ON-LABEL: @three_checks(
; ON:         load atomic volatile i64, ptr @__tsan_shadow_generation acquire
; ON:         call void @__tsan_read4(ptr @g)
; ON:         ret void
; MAX2-LABEL: @three_checks(
; MAX2-NOT:   __tsan_shadow_generation
; MAX2:       call void @__tsan_read4(ptr @g)
; MAX2-NEXT:  load i32, ptr @g
; MAX2:       ret void
define void @three_checks(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr @g, align 4
  %idx = zext i32 %i to i64
  %p = getelementptr inbounds [64 x i32], ptr @arr, i64 0, i64 %idx
  %w = load i32, ptr %p, align 4
  %idx1 = add i64 %idx, 1
  %q = getelementptr inbounds [64 x i32], ptr @arr, i64 0, i64 %idx1
  store i32 %v, ptr %q, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}
