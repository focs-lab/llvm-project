; Phase guard (redis-phase-guard.md), compiler half, accepted shapes, in the
; quiet-thread design. A registered object (park atomic, mutex, cond) is
; registered by the module that defines it, and the main thread's plain
; accesses to it keep their checks. A thread start routine whose start-up
; region (entry to the first release) is safe is attested kind 1: named in the
; spec (start-routine), or found as pthread_create's argument when nothing in
; its region fails. An excluded object keeps its check in front of the skip:
; every access (shutdown) or every write (loading); other accesses get the
; front test. A latch function turns the guard off on entry. Without the spec
; nothing of this is emitted.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard.spec -S 2>&1 | FileCheck %s --check-prefix=PG --implicit-check-not='phase guard refused' --implicit-check-not=__tsan_phase_park --implicit-check-not=__tsan_phase_unpark --implicit-check-not='latch(es)'
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -S | FileCheck %s --check-prefix=NOSPEC --implicit-check-not=__tsan_phase_
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard.spec -tsan-phase-register-excluded -S 2>&1 | FileCheck %s --check-prefix=EXCL --implicit-check-not='phase guard refused'

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.tp = type { i64, [56 x i8] }
%struct.srv = type { i32, i32, i32, i32 }

@io_pending = global [4 x %struct.tp] zeroinitializer, align 64
@io_mutex = global [4 x [40 x i8]] zeroinitializer, align 16
@shared = global i32 0, align 4
@srv = external global %struct.srv, align 4

declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @pthread_cond_wait(ptr, ptr) nounwind
declare i32 @pthread_create(ptr, ptr, ptr, ptr) nounwind
%union.cond = type { [48 x i8] }
%union.mutex = type { [40 x i8] }
@bio_cond = internal global [3 x %union.cond] zeroinitializer, align 8
@bio_mutex = internal global [3 x %union.mutex] zeroinitializer, align 8
@bio_jobs = internal global [3 x ptr] zeroinitializer, align 8

; An I/O-thread loop that no pthread_create here starts and the spec does not
; name: nothing of the guard in it (it becomes quiet at its releases, which the
; main thread acquires).
; PG-LABEL: define ptr @io_main(
; PG-NOT:     __tsan_phase_
; PG:         ret ptr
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
  store atomic i64 0, ptr %slot seq_cst, align 64
  %stop = icmp eq i32 %w1, 0
  br i1 %stop, label %out, label %spin
out:
  ret ptr null
}

; The main thread's plain write to a registered atomic keeps its check: a
; quiet thread's atomic access to it does not end its quiet period.
; PG-LABEL: define void @reset_pending(
; PG-NOT:     tsan.single
; PG:         %tsan.fs.noskip{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, -1073741825
; PG-NOT:     tsan.single
; PG:         store i64 0, ptr %slot
; NOSPEC-LABEL: define void @reset_pending(
; NOSPEC:         tsan.single{{[0-9]*}} = and i32
; NOSPEC:         store i64 0, ptr %slot
define void @reset_pending(i64 %id) sanitize_thread {
  %slot = getelementptr inbounds [4 x %struct.tp], ptr @io_pending, i64 0, i64 %id, i32 0
  store i64 0, ptr %slot, align 64
  ret void
}

; A bio-style worker the spec names: its start-up region locks a registered
; mutex and reads the lock-scoped job list under it before its first release
; (the cond wait), so it passes, gets no latch, and is attested. Its accesses
; to the job list under the mutex go to the lock-scoped entries.
; PG-LABEL: define ptr @bio_main(
; PG-NOT:     __tsan_phase_latch_off
; PG:         call void @__tsan_phase_ls_read(ptr %jobs, i64 8)
; PG-NEXT:    %l = load ptr, ptr %jobs
; PG:         call void @__tsan_phase_ls_read(ptr %lenp, i64 8)
; PG-NEXT:    %len = load i64, ptr %lenp
; PG:         call i32 @pthread_cond_wait(
; PG:         call void @__tsan_phase_ls_write(ptr %lenp, i64 8)
; PG-NEXT:    store i64 0, ptr %lenp
define ptr @bio_main(ptr %arg) sanitize_thread {
entry:
  %type = ptrtoint ptr %arg to i64
  %mtx = getelementptr inbounds [3 x %union.mutex], ptr @bio_mutex, i64 0, i64 %type
  %cnd = getelementptr inbounds [3 x %union.cond], ptr @bio_cond, i64 0, i64 %type
  %jobs = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %type
  %r0 = call i32 @pthread_mutex_lock(ptr %mtx)
  br label %loop
loop:
  %l = load ptr, ptr %jobs, align 8
  %lenp = getelementptr inbounds i8, ptr %l, i64 16
  %len = load i64, ptr %lenp, align 8
  %empty = icmp eq i64 %len, 0
  br i1 %empty, label %wait, label %job
wait:
  %w = call i32 @pthread_cond_wait(ptr %cnd, ptr %mtx)
  br label %loop
job:
  %r1 = call i32 @pthread_mutex_unlock(ptr %mtx)
  %s = load i32, ptr @shared, align 4
  %s1 = add i32 %s, 1
  store i32 %s1, ptr @shared, align 4
  %r2 = call i32 @pthread_mutex_lock(ptr %mtx)
  store i64 0, ptr %lenp, align 8
  br label %loop
}

; The main thread's side. shutdown: every access stays checked; loading: its
; write stays, its read may be skipped; another member may be skipped. (One
; access per function: stock drops a read a write to the same address follows
; in one block.)
; PG-LABEL: define i32 @read_shutdown(
; PG-NOT:     tsan.single
; PG:         %tsan.fs.noskip{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, -1073741825
; PG-NOT:     tsan.single
; PG:         load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 4)
; NOSPEC-LABEL: define i32 @read_shutdown(
; NOSPEC:         tsan.single{{[0-9]*}} = and i32
; NOSPEC:         load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 4)
define i32 @read_shutdown() sanitize_thread {
  %a = load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 4), align 4
  ret i32 %a
}

; PG-LABEL: define i32 @read_loading(
; PG:         tsan.single{{[0-9]*}} = and i32
; PG:         load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 8)
define i32 @read_loading() sanitize_thread {
  %b = load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 8), align 4
  ret i32 %b
}

; PG-LABEL: define void @write_loading(
; PG-NOT:     tsan.single
; PG:         %tsan.fs.noskip{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, -1073741825
; PG-NOT:     tsan.single
; PG:         store i32 1, ptr getelementptr inbounds (i8, ptr @srv, i64 8)
define void @write_loading() sanitize_thread {
  store i32 1, ptr getelementptr inbounds (i8, ptr @srv, i64 8), align 4
  ret void
}

; PG-LABEL: define i32 @read_other(
; PG:         tsan.single{{[0-9]*}} = and i32
; PG:         load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 12)
define i32 @read_other() sanitize_thread {
  %c = load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 12), align 4
  ret i32 %c
}

; PG-LABEL: define void @enable_watchdog(
; PG:         call void @__tsan_phase_latch_off()
; PG:         ret void
; NOSPEC-LABEL: define void @enable_watchdog(
; NOSPEC-NOT:   __tsan_phase_latch_off
define void @enable_watchdog() sanitize_thread {
entry:
  ret void
}

; The automatic start rule: two routines this module passes to pthread_create
; and the spec does not name. auto_ok's start-up region reads a registered
; atomic and then releases: attested. auto_bad reads a plain global first:
; not attested, and no latch either (only a named routine gets latches).
; PG-LABEL: define void @starter(
; An attested routine marks where its region ends (A45a M2): the waiver ends
; there even if the instruction releases nothing at run time.
; PG-LABEL: define ptr @auto_ok(
; PG-NOT:     __tsan_phase_latch_off
; PG:         call void @__tsan_phase_startup_end()
; PG-NEXT:    call void @__tsan_atomic64_store(
; PG-LABEL: define ptr @auto_bad(
; PG-NOT:     __tsan_phase_
; PG:         ret ptr
define void @starter(ptr %t) sanitize_thread {
  %a = call i32 @pthread_create(ptr %t, ptr null, ptr @auto_ok, ptr null)
  %b = call i32 @pthread_create(ptr %t, ptr null, ptr @auto_bad, ptr null)
  ret void
}

define ptr @auto_ok(ptr %arg) sanitize_thread {
  %slot = getelementptr inbounds [4 x %struct.tp], ptr @io_pending, i64 0, i64 1, i32 0
  %v = load atomic i64, ptr %slot acquire, align 64
  store atomic i64 0, ptr %slot release, align 64
  %w = load i32, ptr @shared, align 4
  ret ptr null
}

define ptr @auto_bad(ptr %arg) sanitize_thread {
  %w = load i32, ptr @shared, align 4
  %slot = getelementptr inbounds [4 x %struct.tp], ptr @io_pending, i64 0, i64 1, i32 0
  store atomic i64 0, ptr %slot release, align 64
  ret ptr null
}

; The automatic admission: static globals whose address reaches only atomic
; operations, pthread calls and plain loads and stores are registered without
; the spec (auto_flag, auto_mtx), and the main thread's plain accesses to them
; keep their checks. auto_leak's address goes to another function: not
; registered, and its plain store gets the front test.
@auto_flag = internal global i64 0, align 8
@auto_mtx = internal global [40 x i8] zeroinitializer, align 16
@auto_leak = internal global i64 0, align 8
declare void @take(ptr) nounwind
; PG-LABEL: define void @auto_users(
; PG:         call i64 @__tsan_atomic64_load(ptr @auto_flag
; PG:         {{call|invoke}} i32 @pthread_mutex_lock(ptr @auto_mtx)
; PG-LABEL: define void @auto_main_side(
; PG-NOT:     tsan.single
; PG:         %tsan.fs.noskip{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, -1073741825
; PG-NOT:     tsan.single
; PG:         store i64 0, ptr @auto_flag
; PG:         tsan.single{{[0-9]*}} = and i32
; PG:         store i64 0, ptr @auto_leak
define void @auto_users() sanitize_thread {
  %f = load atomic i64, ptr @auto_flag acquire, align 8
  %r0 = call i32 @pthread_mutex_lock(ptr @auto_mtx)
  %r1 = call i32 @pthread_mutex_unlock(ptr @auto_mtx)
  %l = load atomic i64, ptr @auto_leak acquire, align 8
  call void @take(ptr @auto_leak)
  ret void
}

define void @auto_main_side() sanitize_thread {
  store i64 0, ptr @auto_flag, align 8
  store i64 0, ptr @auto_leak, align 8
  ret void
}

; The constructors come last in the output. The module reports its spec's
; hash and that it skips on the front test (features bit 1) in its runtime
; init; without the spec it calls __tsan_init and has no phase constructor.
; PG-LABEL: define internal void @tsan.module_ctor(
; PG:         call void @__tsan_phase_init(i64 {{-?[1-9][0-9]*}}, i32 2)
; PG-LABEL: define internal void @tsan.phase_ctor(
; PG:         call void @__tsan_phase_register(ptr @io_pending, i64 4, i64 64, i64 64, i32 1)
; PG-NEXT:    call void @__tsan_phase_register(ptr @io_mutex, i64 4, i64 40, i64 40, i32 2)
; PG-NEXT:    call void @__tsan_phase_register(ptr @bio_cond, i64 3, i64 48, i64 48, i32 3)
; PG-NEXT:    call void @__tsan_phase_register(ptr @bio_mutex, i64 3, i64 40, i64 40, i32 2)
; PG-NEXT:    call void @__tsan_phase_register(ptr @auto_flag, i64 1, i64 8, i64 8, i32 1)
; PG-NEXT:    call void @__tsan_phase_register(ptr @auto_mtx, i64 1, i64 40, i64 40, i32 2)
; PG-NEXT:    call void @__tsan_phase_attest(i32 1, ptr @bio_main, i64 {{-?[1-9][0-9]*}})
; PG-NEXT:    call void @__tsan_phase_attest(i32 1, ptr @auto_ok, i64 {{-?[1-9][0-9]*}})
; PG-NEXT:    ret void
; With -tsan-phase-register-excluded the excluded objects follow the park
; objects, kind 4 (exclude-all) and 5 (exclude-writes); srv is only declared
; here, so the defining module registers it and this one does not. The
; lock-scoped job list follows as kind 4 (A47a M2), and the module reports the
; flag as feature bit 2 (=fs, no quiet words: 2 | 4).
; EXCL-LABEL: define internal void @tsan.module_ctor(
; EXCL:         call void @__tsan_phase_init(i64 {{-?[0-9]+}}, i32 6)
; EXCL-LABEL: define internal void @tsan.phase_ctor(
; EXCL:         call void @__tsan_phase_register(ptr @bio_mutex, i64 3, i64 40, i64 40, i32 2)
; EXCL-NOT:     i32 5)
; EXCL:         call void @__tsan_phase_register(ptr @bio_jobs, i64 3, i64 8, i64 8, i32 4)
; EXCL-NOT:     i32 5)
; EXCL:         call void @__tsan_phase_register(ptr @auto_flag
; NOSPEC-LABEL: define internal void @tsan.module_ctor(
; NOSPEC:         call void @__tsan_init()
