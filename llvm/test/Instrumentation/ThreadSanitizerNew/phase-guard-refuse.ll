; Phase guard, compiler half: the checks that refuse the guard, in the
; quiet-thread design. A registered object's address may reach only atomic
; operations and the pthread calls of its kind (a park mutex: pthread_mutex_*
; and a cond wait's mutex argument; a park cond: pthread_cond_*), so that the
; main thread's every plain access to it is one the pass sees and keeps
; checked. Each module below differs from the accepted shape (good.ll, the
; control: nothing refused, no latch) in one thing; each refusal prints a
; warning and makes the module's phase constructor call __tsan_phase_latch_off,
; which turns the guard off for the whole process. -tsan-phase-guard-strict
; makes it an error. A spec still written for the park-region design is
; refused as a whole.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/good.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard.spec -S 2>&1 | FileCheck %s --check-prefix=GOOD --implicit-check-not='phase guard refused' --implicit-check-not=__tsan_phase_latch_off
; RUN: opt < %t/atomic-escape.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard.spec -S 2>&1 | FileCheck %s --check-prefixes=ATOMIC,LATCH
; RUN: opt < %t/mutex-stored.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard.spec -S 2>&1 | FileCheck %s --check-prefixes=MUTEX,LATCH
; RUN: opt < %t/cond-kind.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard.spec -S 2>&1 | FileCheck %s --check-prefixes=COND,LATCH
; RUN: opt < %t/good.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-retired.spec -S 2>&1 | FileCheck %s --check-prefixes=RETIRED,LATCH
; RUN: not opt < %t/atomic-escape.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard.spec -tsan-phase-guard-strict -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=STRICT

; GOOD-LABEL: define internal void @tsan.phase_ctor(
; GOOD:         call void @__tsan_phase_register(ptr @io_pending, i64 4, i64 64, i64 64, i32 1)
; GOOD-NEXT:    call void @__tsan_phase_register(ptr @io_mutex, i64 4, i64 40, i64 40, i32 2)
; GOOD-NEXT:    call void @__tsan_phase_register(ptr @bio_cond, i64 3, i64 48, i64 48, i32 3)
; GOOD-NEXT:    call void @__tsan_phase_register(ptr @bio_mutex, i64 3, i64 40, i64 40, i32 2)
; ATOMIC: warning: tsan phase guard refused: the address of park atomic io_pending is passed to take
; MUTEX: warning: tsan phase guard refused: the address of park mutex io_mutex is stored to memory
; COND: warning: tsan phase guard refused: the address of park cond bio_cond is passed to pthread_mutex_lock
; RETIRED: warning: tsan phase guard refused: {{.*}}phase-guard-retired.spec:3: park-function is retired; name a thread start routine the runtime should count from its first release with start-routine
; LATCH-LABEL: define internal void @tsan.phase_ctor(
; LATCH:         call void @__tsan_phase_latch_off()
; LATCH-NEXT:    ret void
; STRICT: LLVM ERROR: tsan phase guard refused: the address of park atomic io_pending is passed to take

;--- good.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.tp = type { i64, [56 x i8] }
%union.cond = type { [48 x i8] }
%union.mutex = type { [40 x i8] }
@io_pending = global [4 x %struct.tp] zeroinitializer, align 64
@io_mutex = global [4 x [40 x i8]] zeroinitializer, align 16
@bio_cond = internal global [3 x %union.cond] zeroinitializer, align 8
@bio_mutex = internal global [3 x %union.mutex] zeroinitializer, align 8
@shared = global i32 0, align 4
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @pthread_cond_wait(ptr, ptr) nounwind
declare i32 @pthread_cond_signal(ptr) nounwind
define ptr @io_main(ptr %arg) sanitize_thread {
entry:
  %id = ptrtoint ptr %arg to i64
  %slot = getelementptr inbounds [4 x %struct.tp], ptr @io_pending, i64 0, i64 %id, i32 0
  %mtx = getelementptr inbounds [4 x [40 x i8]], ptr @io_mutex, i64 0, i64 %id
  br label %spin
spin:
  %v = load atomic i64, ptr %slot seq_cst, align 64
  %z = icmp eq i64 %v, 0
  br i1 %z, label %park, label %work
park:
  %r1 = call i32 @pthread_mutex_lock(ptr %mtx)
  %r2 = call i32 @pthread_mutex_unlock(ptr %mtx)
  br label %spin
work:
  %w = load i32, ptr @shared, align 4
  %w1 = add i32 %w, 1
  store i32 %w1, ptr @shared, align 4
  %old = atomicrmw xchg ptr %slot, i64 0 seq_cst, align 64
  br label %spin
}
define void @bio_wake(i64 %type) sanitize_thread {
  %mtx = getelementptr inbounds [3 x %union.mutex], ptr @bio_mutex, i64 0, i64 %type
  %cnd = getelementptr inbounds [3 x %union.cond], ptr @bio_cond, i64 0, i64 %type
  %r0 = call i32 @pthread_mutex_lock(ptr %mtx)
  %r1 = call i32 @pthread_cond_signal(ptr %cnd)
  %r2 = call i32 @pthread_cond_wait(ptr %cnd, ptr %mtx)
  %r3 = call i32 @pthread_mutex_unlock(ptr %mtx)
  ret void
}

;--- atomic-escape.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.tp = type { i64, [56 x i8] }
@io_pending = global [4 x %struct.tp] zeroinitializer, align 64
declare void @take(ptr) nounwind
define void @leak(i64 %id) sanitize_thread {
  %slot = getelementptr inbounds [4 x %struct.tp], ptr @io_pending, i64 0, i64 %id, i32 0
  call void @take(ptr %slot)
  ret void
}

;--- mutex-stored.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@io_mutex = global [4 x [40 x i8]] zeroinitializer, align 16
@slot_of = global ptr null, align 8
define void @leak(i64 %id) sanitize_thread {
  %mtx = getelementptr inbounds [4 x [40 x i8]], ptr @io_mutex, i64 0, i64 %id
  store ptr %mtx, ptr @slot_of, align 8
  ret void
}

;--- cond-kind.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%union.cond = type { [48 x i8] }
@bio_cond = internal global [3 x %union.cond] zeroinitializer, align 8
declare i32 @pthread_mutex_lock(ptr)
define void @wrong(i64 %type) sanitize_thread {
  %cnd = getelementptr inbounds [3 x %union.cond], ptr @bio_cond, i64 0, i64 %type
  %r = call i32 @pthread_mutex_lock(ptr %cnd)
  ret void
}
