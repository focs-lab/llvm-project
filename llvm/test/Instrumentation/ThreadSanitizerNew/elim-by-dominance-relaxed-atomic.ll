; -tsan-de-relaxed-atomic-nosync: a relaxed (monotonic or unordered) atomic
; load, store, read-modify-write, or a compare-exchange whose success and
; failure orders are both relaxed, that the pass lowers to a __tsan_atomic*
; entry, moves no clock in the runtime. It blocks neither dominance nor
; post-dominance elimination, nor the loop guard, and a callee whose only
; atomics are such is sync-free. Any acquire or release component still
; blocks, as does an atomic the pass leaves to the backend. Post-dominance still
; needs the cover to be reached, so a relaxed spin keeps blocking it.
;
; Prefix P2 means two checks of @x remain (no elimination), P1 exactly one.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefixes=CHECK,P2,DOMOFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-relaxed-atomic-nosync -S | FileCheck %s --check-prefixes=CHECK,P1,DOMON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -S | FileCheck %s --check-prefixes=CHECK,P2,PDOFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -tsan-de-relaxed-atomic-nosync -S | FileCheck %s --check-prefixes=CHECK,P1,PDON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-relaxed-atomic-nosync -tsan-sfi-directional -tsan-sfi-judge-calls -S | FileCheck %s --check-prefix=DIRDOM
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -tsan-de-relaxed-atomic-nosync -tsan-sfi-directional -tsan-sfi-judge-calls -S | FileCheck %s --check-prefix=DIRPD
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-loop-guard -tsan-loop-guard-skip-sync-every-iteration=false -S | FileCheck %s --check-prefix=LGOFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-loop-guard -tsan-loop-guard-skip-sync-every-iteration=false -tsan-de-relaxed-atomic-nosync -S | FileCheck %s --check-prefix=LGON

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@f = global i32 0, align 4
@g = global i32 0, align 4
@big = global i256 0, align 32
@m = global [40 x i8] zeroinitializer, align 8

declare i32 @pthread_mutex_lock(ptr)

; ---- The relaxed forms: one check with the flag, in either direction.

; CHECK-LABEL: @across_relaxed_load(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_relaxed_load() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = load atomic i32, ptr @f monotonic, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_unordered_load(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_unordered_load() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = load atomic i32, ptr @f unordered, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_volatile_relaxed_load(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_volatile_relaxed_load() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = load atomic volatile i16, ptr @f monotonic, align 2
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_relaxed_store(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_relaxed_store() sanitize_thread {
  store i32 1, ptr @x, align 4
  store atomic i32 1, ptr @f monotonic, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_relaxed_rmw(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_relaxed_rmw() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = atomicrmw add ptr @f, i32 1 monotonic, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_relaxed_cas(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_relaxed_cas() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = cmpxchg weak ptr @f, i32 0, i32 1 monotonic monotonic, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; A relaxed atomic on the covered address itself: it is an access like any
; other (at worst it evicts the cover's record, the eviction caveat).
; CHECK-LABEL: @across_relaxed_same_address(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_relaxed_same_address() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = load atomic i32, ptr @x monotonic, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; Across blocks.
; CHECK-LABEL: @across_relaxed_blocks(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_relaxed_blocks(i1 %c) sanitize_thread {
entry:
  store i32 1, ptr @x, align 4
  br i1 %c, label %then, label %join
then:
  %a = load atomic i32, ptr @f monotonic, align 4
  br label %join
join:
  store i32 2, ptr @x, align 4
  ret void
}

; A single-thread-scope read-modify-write is lowered like any other.
; CHECK-LABEL: @across_singlethread_rmw(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_singlethread_rmw() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = atomicrmw add ptr @f, i32 1 syncscope("singlethread") monotonic, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; ---- Still blocking, in both directions, with and without the flag.

; CHECK-LABEL: @across_acquire_load(
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:         ret void
define void @across_acquire_load() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = load atomic i32, ptr @f acquire, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_release_store(
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:         ret void
define void @across_release_store() sanitize_thread {
  store i32 1, ptr @x, align 4
  store atomic i32 1, ptr @f release, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_seq_cst_rmw(
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:         ret void
define void @across_seq_cst_rmw() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = atomicrmw add ptr @f, i32 1 seq_cst, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; Release on success, relaxed on failure: the success path releases.
; CHECK-LABEL: @across_release_relaxed_cas(
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:         ret void
define void @across_release_relaxed_cas() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = cmpxchg ptr @f, i32 0, i32 1 release monotonic, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; Relaxed on success, acquire on failure: the failure path acquires.
; CHECK-LABEL: @across_relaxed_acquire_cas(
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:         ret void
define void @across_relaxed_acquire_cas() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = cmpxchg ptr @f, i32 0, i32 1 monotonic acquire, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; No runtime entry for umax: the backend expands it, and the rule stays off.
; CHECK-LABEL: @across_unlowered_rmw(
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:         ret void
define void @across_unlowered_rmw() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = atomicrmw umax ptr @f, i32 1 monotonic, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; No runtime entry for 256 bits: the backend may call libatomic, which locks.
; CHECK-LABEL: @across_oversized_load(
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:         ret void
define void @across_oversized_load() sanitize_thread {
  store i32 1, ptr @x, align 4
  %a = load atomic i256, ptr @big monotonic, align 32
  store i32 2, ptr @x, align 4
  ret void
}

; ---- Termination: dominance needs none, post-dominance needs the cover to be
; reached, and a relaxed spin may not end.

; CHECK-LABEL: @across_relaxed_spin(
; DOMOFF-COUNT-2: call void @__tsan_write4(ptr @x)
; DOMON:          call void @__tsan_write4_keep(ptr @x)
; DOMON-NOT:      call void @__tsan_write4{{(_keep)?}}(ptr @x)
; PDOFF-COUNT-2:  call void @__tsan_write4(ptr @x)
; PDON-COUNT-2:   call void @__tsan_write4(ptr @x)
; CHECK:          ret void
define void @across_relaxed_spin() sanitize_thread {
entry:
  store i32 1, ptr @x, align 4
  br label %spin
spin:
  %v = load atomic i32, ptr @f monotonic, align 4
  %c = icmp eq i32 %v, 0
  br i1 %c, label %spin, label %exit
exit:
  store i32 2, ptr @x, align 4
  ret void
}

; ---- Sync-free summaries.

define void @relaxed_callee() nounwind {
  %a = load atomic i32, ptr @f monotonic, align 4
  ret void
}

define void @acquire_callee() nounwind {
  %a = load atomic i32, ptr @f acquire, align 4
  ret void
}

define void @relaxed_spin_callee() nounwind {
entry:
  br label %spin
spin:
  %v = load atomic i32, ptr @f monotonic, align 4
  %c = icmp eq i32 %v, 0
  br i1 %c, label %spin, label %exit
exit:
  ret void
}

define void @relaxed_lock_callee() nounwind {
  %a = load atomic i32, ptr @f monotonic, align 4
  %r = call i32 @pthread_mutex_lock(ptr @m)
  ret void
}

; A callee whose only atomic is relaxed is sync-free with the flag.
; CHECK-LABEL: @across_relaxed_call(
; P2-COUNT-2:    call void @__tsan_write4(ptr @x)
; P1:            call void @__tsan_write4_keep(ptr @x)
; P1-NOT:        call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         ret void
define void @across_relaxed_call() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @relaxed_callee()
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_acquire_call(
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:         ret void
define void @across_acquire_call() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @acquire_callee()
  store i32 2, ptr @x, align 4
  ret void
}

; Sync-free, but it may not return: dominance crosses it, post-dominance not.
; CHECK-LABEL: @across_relaxed_spin_call(
; DOMOFF-COUNT-2: call void @__tsan_write4(ptr @x)
; DOMON:          call void @__tsan_write4_keep(ptr @x)
; DOMON-NOT:      call void @__tsan_write4{{(_keep)?}}(ptr @x)
; PDOFF-COUNT-2:  call void @__tsan_write4(ptr @x)
; PDON-COUNT-2:   call void @__tsan_write4(ptr @x)
; CHECK:          ret void
define void @across_relaxed_spin_call() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @relaxed_spin_callee()
  store i32 2, ptr @x, align 4
  ret void
}

; Directional summaries: a relaxed atomic and a lock acquire summarise as an
; acquire, which dominance crosses and post-dominance does not.
; DIRDOM-LABEL: @across_relaxed_lock_call(
; DIRDOM:        call void @__tsan_write4_keep(ptr @x)
; DIRDOM-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; DIRDOM:        ret void
; DIRPD-LABEL:  @across_relaxed_lock_call(
; DIRPD-COUNT-2: call void @__tsan_write4(ptr @x)
; DIRPD:         ret void
define void @across_relaxed_lock_call() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @relaxed_lock_callee()
  store i32 2, ptr @x, align 4
  ret void
}

; ---- Lowering: the orders the runtime receives (0 = mo_relaxed).
; CHECK-LABEL: @lowering(
; CHECK:         call i32 @__tsan_atomic32_load(ptr @f, i32 0)
; CHECK:         call i32 @__tsan_atomic32_load(ptr @f, i32 0)
; CHECK:         call void @__tsan_atomic32_store(ptr @f, i32 1, i32 0)
; CHECK:         call i32 @__tsan_atomic32_fetch_add(ptr @f, i32 1, i32 0)
; CHECK:         call i32 @__tsan_atomic32_compare_exchange_val(ptr @f, i32 0, i32 1, i32 0, i32 0)
; CHECK:         ret void
define void @lowering() sanitize_thread {
  %a = load atomic i32, ptr @f monotonic, align 4
  %b = load atomic i32, ptr @f unordered, align 4
  store atomic i32 1, ptr @f monotonic, align 4
  %c = atomicrmw add ptr @f, i32 1 monotonic, align 4
  %d = cmpxchg ptr @f, i32 0, i32 1 monotonic monotonic, align 4
  ret void
}

; ---- The loop guard (with every loop guarded, so that the sync points show;
; by default a loop that syncs in every iteration is not guarded at all):
; without the flag each relaxed atomic bumps the loop's
; count, with it none does; a release, or a compare-exchange that releases on
; success, still bumps. An acquire bumps too (conservative: the guard reasons
; like dominance, which an acquire does not block).

; LGOFF-LABEL: @guard_across_relaxed(
; LGOFF:         call void @__tsan_read4(ptr @g)
; LGOFF:         call i32 @__tsan_atomic32_load(ptr @f, i32 0)
; LGOFF:         add i64 %{{.*}}, 1
; LGOFF-NEXT:    call void @__tsan_atomic32_store(ptr @f, i32 1, i32 0)
; LGOFF-NEXT:    add i64 %{{.*}}, 1
; LGOFF:         call i32 @__tsan_atomic32_fetch_add(ptr @f, i32 1, i32 0)
; LGOFF-NEXT:    add i64 %{{.*}}, 1
; LGOFF:         call i32 @__tsan_atomic32_compare_exchange_val(
; LGOFF:         add i64 %{{.*}}, 1
; LGOFF:         ret void
; LGON-LABEL: @guard_across_relaxed(
; LGON:          load atomic volatile i64, ptr @__tsan_shadow_generation acquire
; LGON:          call void @__tsan_read4(ptr @g)
; LGON:          call i32 @__tsan_atomic32_load(ptr @f, i32 0)
; LGON-NOT:      add i64
; LGON:          ret void
define void @guard_across_relaxed(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr @g, align 4
  %a = load atomic i32, ptr @f monotonic, align 4
  store atomic i32 1, ptr @f monotonic, align 4
  %b = atomicrmw add ptr @f, i32 1 monotonic, align 4
  %c = cmpxchg ptr @f, i32 0, i32 1 monotonic monotonic, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; LGON-LABEL: @guard_across_release(
; LGON:          call void @__tsan_atomic32_store(ptr @f, i32 1, i32 3)
; LGON-NEXT:     add i64 %{{.*}}, 1
; LGON:          ret void
define void @guard_across_release(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr @g, align 4
  store atomic i32 1, ptr @f release, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; LGON-LABEL: @guard_across_release_relaxed_cas(
; LGON:          call i32 @__tsan_atomic32_compare_exchange_val(ptr @f, i32 0, i32 1, i32 3, i32 0)
; LGON:          add i64 %{{.*}}, 1
; LGON:          ret void
define void @guard_across_release_relaxed_cas(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr @g, align 4
  %c = cmpxchg ptr @f, i32 0, i32 1 release monotonic, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; LGON-LABEL: @guard_across_acquire(
; LGON:          call i32 @__tsan_atomic32_load(ptr @f, i32 2)
; LGON:          add i64 %{{.*}}, 1
; LGON:          ret void
define void @guard_across_acquire(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr @g, align 4
  %a = load atomic i32, ptr @f acquire, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}
