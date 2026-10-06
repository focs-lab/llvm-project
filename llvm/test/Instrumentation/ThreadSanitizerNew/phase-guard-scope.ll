; Phase guard, compiler half, part 2 (redis-phase-guard.md, "Corrections"):
; the lock scope of a bio-style job list, the start of a cond parker, returning
; signal handlers, frozen pointer members (refused since A48b L1), and where
; an excluded member's address may go. good.ll is accepted (no refusal); each other module differs
; in one thing and is refused (a warning, and the module's phase constructor
; turns the guard off).

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/good.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S 2>&1 | FileCheck %s --check-prefix=GOOD --implicit-check-not='phase guard refused'
; RUN: opt < %t/outside.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=OUTSIDE
; RUN: opt < %t/index.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=INDEX
; RUN: opt < %t/notstatic.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=NOTSTATIC
; RUN: opt < %t/capture.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=CAPTURE
; RUN: opt < %t/handler-bad.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=HANDLER
; RUN: echo 'frozen srv.logfile @24:8' > %t/frozen.spec
; RUN: opt < %t/frozen-bad.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/frozen.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=FROZEN
; RUN: opt < %t/escape-bad.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ESCAPE
; RUN: opt < %t/config.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S 2>&1 | FileCheck %s --check-prefix=CONFIG --implicit-check-not='phase guard refused'
; RUN: opt < %t/helper-bad.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=HELPER
; RUN: opt < %t/handler-libarg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=LIBARG
; RUN: opt < %t/handler-subarg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=SUBARG
; RUN: opt < %t/handler-longjmp.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=LONGJMP
; RUN: opt < %t/handler-noreturn.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%S/Inputs/phase-guard-scope.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=NORETURN

; The start of bio_main (start-routine): an error path that logs gets a latch;
; the affinity helper, given a pointer it may read through, gets a latch if
; that pointer is not null. It is attested all the same (kind 1), as are the
; two handlers that pass their check (kind 2).
; GOOD: remark: tsan phase guard: bio_main's start has 2 latch(es)
; Under bio_mutex[type] the lock-scoped list and count go to the lock-scoped
; entries; bio_init's unlocked stores keep their checks in front of the skip
; and do not (the negative twin).
; GOOD-LABEL: define void @submit(
; GOOD:         call i32 @pthread_mutex_lock(
; GOOD:         call void @__tsan_phase_ls_read(ptr %jobs, i64 8)
; GOOD-NEXT:    %l = load ptr, ptr %jobs
; GOOD:         call void @__tsan_phase_ls_write(ptr %pend, i64 8)
; GOOD-NEXT:    store i64 {{.*}}, ptr %pend
; GOOD:         call i32 @pthread_mutex_unlock(
; GOOD-LABEL: define void @bio_init(
; GOOD-NOT:     tsan.single
; GOOD-NOT:     __tsan_phase_ls_
; GOOD:         %tsan.fs.noskip{{[0-9]*}} = and i32
; GOOD-NOT:     __tsan_phase_ls_
; GOOD:         ret void
; GOOD-LABEL: define ptr @bio_main(
; GOOD:         call void @__tsan_phase_latch_off()
; GOOD-NEXT:    call void @log_error(
; GOOD:         [[NN:%[0-9a-z.]+]] = icmp ne ptr %cpus, null
; GOOD-NEXT:    br i1 [[NN]], label %[[L:[0-9A-Za-z._]+]], label
; GOOD:       {{^}}[[L]]:
; GOOD-NEXT:    call void @__tsan_phase_latch_off()
; GOOD:         call void @setAffinity(ptr %cpus)
; GOOD-NOT:     __tsan_phase_park
; GOOD:         call i32 @pthread_cond_wait(
; The handler's path that cannot return (its second signal: removeTemp, exit)
; is not checked; entering it ends T's quiet period at run time (A45b R3).
; GOOD-LABEL: define void @onShutdown(
; GOOD:       die:
; GOOD-NEXT:    call void @__tsan_phase_quiet_end()
; GOOD-NEXT:    call void @removeTemp()
; GOOD-LABEL: define internal void @tsan.phase_ctor(
; GOOD:         call void @__tsan_phase_register(ptr @bio_cond, i64 3, i64 48, i64 48, i32 3)
; GOOD-NEXT:    call void @__tsan_phase_register(ptr @bio_mutex, i64 3, i64 40, i64 40, i32 2)
; GOOD-NEXT:    call void @__tsan_phase_attest(i32 1, ptr @bio_main, i64 {{-?[1-9][0-9]*}})
; GOOD-NEXT:    call void @__tsan_phase_attest(i32 2, ptr @onShutdown, i64 {{-?[1-9][0-9]*}})
; GOOD-NEXT:    call void @__tsan_phase_attest(i32 2, ptr @logFromHandler, i64 {{-?[1-9][0-9]*}})
; GOOD-NEXT:    ret void
; OUTSIDE: warning: tsan phase guard refused: submit: a lock-scoped list is passed outside its mutex
; INDEX: warning: tsan phase guard refused: submit: a lock-scoped list is passed outside its mutex
; NOTSTATIC: warning: tsan phase guard refused: lock-scoped bio_jobs is not static: other modules could touch it
; CAPTURE: warning: tsan phase guard refused: listAddNodeTail may capture its lock-scoped argument 0
; HANDLER: warning: tsan phase guard refused: handler onShutdown writes memory the main thread may skip reading
; FROZEN: warning: tsan phase guard refused: the spec names frozen pointees, which the guard does not accept
; ESCAPE: warning: tsan phase guard refused: the address of excluded srv.shutdown is passed to take_address
; CONFIG-LABEL: define void @config_set(
; CONFIG:         tsan.single{{[0-9]*}} = and i32
; CONFIG:         %field = load ptr, ptr %slot
; CONFIG-NOT:     tsan.single
; CONFIG:         store ptr %v, ptr %field
; HELPER: warning: tsan phase guard refused: startup helper setAffinity writes memory that is not its stack
; LIBARG: warning: tsan phase guard refused: handler onShutdown passes a shared pointer to write
; SUBARG: warning: tsan phase guard refused: handler onShutdown passes a shared pointer to logFromHandler
; LONGJMP: warning: tsan phase guard refused: handler onShutdown leaves by longjmp
; NORETURN: warning: tsan phase guard refused: handler onShutdown has no path that returns

;--- good.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%union.cond = type { [48 x i8] }
%union.mutex = type { [40 x i8] }
%struct.list = type { ptr, ptr, i64 }
%struct.srv = type { i32, i32, i32, i32, i32, i32, ptr, i32, i32, ptr }
@bio_cond = internal global [3 x %union.cond] zeroinitializer, align 8
@bio_mutex = internal global [3 x %union.mutex] zeroinitializer, align 8
@bio_jobs = internal global [3 x ptr] zeroinitializer, align 8
@bio_pending = internal global [3 x i64] zeroinitializer, align 8
@srv = external global %struct.srv, align 8
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare i32 @pthread_cond_wait(ptr, ptr) nounwind
declare ptr @listCreate() nounwind
declare void @listAddNodeTail(ptr, ptr) nounwind
declare void @setAffinity(ptr) nounwind
declare void @log_error() nounwind
declare i64 @write(i32, ptr, i64) nounwind
declare i64 @strlen(ptr) nounwind
declare i32 @getpid() nounwind
declare void @exit(i32) noreturn nounwind
declare void @removeTemp() nounwind

; The main thread's side: under bio_mutex[type] the list goes to its helper and
; bio_pending[type] may be skipped; bio_init's unlocked stores stay checked.
define void @submit(i64 %type, ptr %job) sanitize_thread {
  %mtx = getelementptr inbounds [3 x %union.mutex], ptr @bio_mutex, i64 0, i64 %type
  %jobs = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %type
  %pend = getelementptr inbounds [3 x i64], ptr @bio_pending, i64 0, i64 %type
  %r0 = call i32 @pthread_mutex_lock(ptr %mtx)
  %l = load ptr, ptr %jobs, align 8
  call void @listAddNodeTail(ptr %l, ptr %job)
  %p = load i64, ptr %pend, align 8
  %p1 = add i64 %p, 1
  store i64 %p1, ptr %pend, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %mtx)
  ret void
}

define void @bio_init(i64 %j) sanitize_thread {
  %jobs = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %j
  %pend = getelementptr inbounds [3 x i64], ptr @bio_pending, i64 0, i64 %j
  %l = call ptr @listCreate()
  store ptr %l, ptr %jobs, align 8
  store i64 0, ptr %pend, align 8
  ret void
}

define ptr @bio_main(ptr %arg) sanitize_thread {
entry:
  %type = ptrtoint ptr %arg to i64
  %bad = icmp uge i64 %type, 3
  br i1 %bad, label %err, label %start
err:
  call void @log_error()
  ret ptr null
start:
  %cpus = load ptr, ptr getelementptr inbounds (i8, ptr @srv, i64 40), align 8
  call void @setAffinity(ptr %cpus)
  %mtx = getelementptr inbounds [3 x %union.mutex], ptr @bio_mutex, i64 0, i64 %type
  %cnd = getelementptr inbounds [3 x %union.cond], ptr @bio_cond, i64 0, i64 %type
  %jobs = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %type
  %r0 = call i32 @pthread_mutex_lock(ptr %mtx)
  br label %loop
loop:
  %l = load ptr, ptr %jobs, align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %len = load i64, ptr %lenp, align 8
  %empty = icmp eq i64 %len, 0
  br i1 %empty, label %wait, label %job
wait:
  %w = call i32 @pthread_cond_wait(ptr %cnd, ptr %mtx)
  br label %loop
job:
  %r1 = call i32 @pthread_mutex_unlock(ptr %mtx)
  %r2 = call i32 @pthread_mutex_lock(ptr %mtx)
  br label %loop
}

; A handler that returns: it reads loading, writes shutdown and lastsig, and
; logs through a handler helper that reads the logfile member (not its string:
; frozen is refused); its second-signal path ends in exit.
define void @onShutdown(i32 %sig) sanitize_thread {
entry:
  %again = load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 4), align 4
  %twice = icmp ne i32 %again, 0
  br i1 %twice, label %die, label %go
die:
  call void @removeTemp()
  call void @exit(i32 1)
  unreachable
go:
  %ld = load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 8), align 4
  call void @logFromHandler(i32 3, ptr @msg)
  store i32 1, ptr getelementptr inbounds (i8, ptr @srv, i64 4), align 4
  store i32 %sig, ptr getelementptr inbounds (i8, ptr @srv, i64 16), align 4
  ret void
}
@msg = private constant [5 x i8] c"bye\0A\00"
define void @logFromHandler(i32 %level, ptr %m) sanitize_thread {
  %lf = load ptr, ptr getelementptr inbounds (i8, ptr @srv, i64 24), align 8
  %v = load i32, ptr getelementptr inbounds (i8, ptr @srv, i64 32), align 4
  %n = call i64 @strlen(ptr %m)
  %w = call i64 @write(i32 1, ptr %m, i64 %n)
  ret void
}

;--- outside.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%union.mutex = type { [40 x i8] }
@bio_mutex = internal global [3 x %union.mutex] zeroinitializer, align 8
@bio_jobs = internal global [3 x ptr] zeroinitializer, align 8
declare void @listAddNodeTail(ptr, ptr) nounwind
define void @submit(i64 %type, ptr %job) sanitize_thread {
  %jobs = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %type
  %l = load ptr, ptr %jobs, align 8
  call void @listAddNodeTail(ptr %l, ptr %job)
  ret void
}

;--- index.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%union.mutex = type { [40 x i8] }
@bio_mutex = internal global [3 x %union.mutex] zeroinitializer, align 8
@bio_jobs = internal global [3 x ptr] zeroinitializer, align 8
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare void @listAddNodeTail(ptr, ptr) nounwind
define void @submit(i64 %type, ptr %job) sanitize_thread {
  %r0 = call i32 @pthread_mutex_lock(ptr @bio_mutex)
  %jobs = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %type
  %l = load ptr, ptr %jobs, align 8
  call void @listAddNodeTail(ptr %l, ptr %job)
  %r1 = call i32 @pthread_mutex_unlock(ptr @bio_mutex)
  ret void
}

;--- notstatic.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%union.mutex = type { [40 x i8] }
@bio_mutex = internal global [3 x %union.mutex] zeroinitializer, align 8
@bio_jobs = global [3 x ptr] zeroinitializer, align 8
define ptr @peek(i64 %type) sanitize_thread {
  %jobs = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %type
  %l = load ptr, ptr %jobs, align 8
  ret ptr null
}

;--- capture.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@kept = global ptr null, align 8
define void @listAddNodeTail(ptr %list, ptr %v) sanitize_thread {
  store ptr %list, ptr @kept, align 8
  ret void
}

;--- handler-bad.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i32, i32, i32, i32, i32, i32, ptr, i32, i32, ptr }
@srv = external global %struct.srv, align 8
define void @onShutdown(i32 %sig) sanitize_thread {
  store i32 %sig, ptr getelementptr inbounds (i8, ptr @srv, i64 12), align 4
  ret void
}

;--- frozen-bad.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i32, i32, i32, i32, i32, i32, ptr, i32, i32, ptr }
@srv = external global %struct.srv, align 8
define void @scribble() sanitize_thread {
  %lf = load ptr, ptr getelementptr inbounds (i8, ptr @srv, i64 24), align 8
  store i8 0, ptr %lf, align 1
  ret void
}

;--- escape-bad.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i32, i32, i32, i32, i32, i32, ptr, i32, i32, ptr }
@srv = external global %struct.srv, align 8
declare void @take_address(ptr) nounwind
define void @leak() sanitize_thread {
  call void @take_address(ptr getelementptr inbounds (i8, ptr @srv, i64 4))
  ret void
}

;--- config.ll
; The config table holds excluded members' addresses (logfile, cpulist); the
; table's module keeps every access through a loaded pointer checked.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i32, i32, i32, i32, i32, i32, ptr, i32, i32, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [2 x ptr] [ptr getelementptr inbounds (i8, ptr @srv, i64 24), ptr getelementptr inbounds (i8, ptr @srv, i64 40)], align 8
define void @config_set(i64 %i, ptr %v) sanitize_thread {
  %slot = getelementptr inbounds [2 x ptr], ptr @static_configs, i64 0, i64 %i
  %field = load ptr, ptr %slot, align 8
  store ptr %v, ptr %field, align 8
  ret void
}

;--- helper-bad.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@last = global ptr null, align 8
define void @setAffinity(ptr %cpus) sanitize_thread {
  store ptr %cpus, ptr @last, align 8
  ret void
}

;--- handler-libarg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@gbuf = global [8 x i8] zeroinitializer, align 1
declare i64 @write(i32, ptr, i64) nounwind
define void @onShutdown(i32 %sig) sanitize_thread {
  %w = call i64 @write(i32 2, ptr @gbuf, i64 8)
  ret void
}

;--- handler-subarg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@gbuf = global [8 x i8] zeroinitializer, align 1
declare void @logFromHandler(i32, ptr) nounwind
define void @onShutdown(i32 %sig) sanitize_thread {
  call void @logFromHandler(i32 3, ptr @gbuf)
  ret void
}

;--- handler-longjmp.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@env = global [200 x i8] zeroinitializer, align 16
declare void @longjmp(ptr, i32) noreturn nounwind
define void @onShutdown(i32 %sig) sanitize_thread {
entry:
  %c = icmp eq i32 %sig, 2
  br i1 %c, label %jump, label %done
jump:
  call void @longjmp(ptr @env, i32 1)
  unreachable
done:
  ret void
}

;--- handler-noreturn.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
declare void @exit(i32) noreturn nounwind
define void @onShutdown(i32 %sig) sanitize_thread {
  call void @exit(i32 0)
  unreachable
}
