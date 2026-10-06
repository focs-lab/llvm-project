; Phase guard, the fixes for audit A45b (redis-phase-guard.md 3), each with
; an accepted twin.
; - R1, an access whose address may be an excluded member or a park object
;   through a select or a phi keeps its check in front of the skip; the twin,
;   into an object that is none of those, gets the front test. A lock-scoped
;   slot's address may not reach a select or a phi at all (R4): refused, and
;   the access keeps its check as well.
; - R2, an automatic start routine that hands a mutable global to a library
;   call (strlen reads it, time writes it) is not attested; the twins hand
;   their own stack and constant data, and are.
; - R8, a release fence does not end a start region (the runtime has no
;   fence): the plain read after it is in the region and fails it.
; - R6, a unit whose own uses of a global the whole-program record lists hand
;   its address elsewhere (a call, or a select the admission does not follow)
;   is refused; the twin, which only stores to it, is accepted. The record the
;   unit read is folded into the hash it reports.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/r1.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/r1.spec -S 2>&1 | FileCheck %s --check-prefix=R1 --implicit-check-not='phase guard refused'
; RUN: opt < %t/r1ls.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/r1.spec -S 2>&1 | FileCheck %s --check-prefix=R1LS
; RUN: opt < %t/r2.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -S 2>&1 | FileCheck %s --check-prefix=R2 --implicit-check-not='phase guard refused'
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 %t/linked.ll
; RUN: opt < %t/leak.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>&1 | FileCheck %s --check-prefix=LEAK
; RUN: opt < %t/select.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>&1 | FileCheck %s --check-prefix=SELECTU
; RUN: opt < %t/plain.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>&1 | FileCheck %s --check-prefix=PLAINU --implicit-check-not='phase guard refused'
; RUN: opt < %t/plain.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S | grep -o '__tsan_phase_init(i64 [-0-9]*' > %t/with-record
; RUN: opt < %t/plain.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -S | grep -o '__tsan_phase_init(i64 [-0-9]*' > %t/without-record
; RUN: not diff %t/with-record %t/without-record
; A record written for another build (here another summary id) is dropped by
; openSummary, and the unit reports the hash of no record (A47b M6).
; RUN: opt < %t/plain.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t2 -S 2>/dev/null | grep -o '__tsan_phase_init(i64 [-0-9]*' > %t/other-id
; RUN: diff %t/other-id %t/without-record

; R1-LABEL: define void @sunk_excluded(
; R1-NOT:     tsan.single
; R1:         %tsan.fs.noskip{{[0-9]*}} = and i32
; R1:         store i32 %v, ptr %p
; R1-LABEL: define void @sunk_plain(
; R1:         tsan.single{{[0-9]*}} = and i32
; R1:         store i32 %v, ptr %p
; R1-LABEL: define void @phi_park(
; R1-NOT:     tsan.single
; R1:         %tsan.fs.noskip{{[0-9]*}} = and i32
; R1:         store i64 0, ptr %p
; R1LS-DAG: warning: tsan phase guard refused: the address of lock-scoped jobs flows into a phi or select
; R1LS-DAG: warning: tsan phase guard refused: the address of lock-scoped jobs is passed to llvm.memset
; R1LS-LABEL: define void @select_lock_scoped(
; R1LS-NOT:     __tsan_phase_ls_
; R1LS-NOT:     tsan.single
; R1LS:         %tsan.fs.noskip{{[0-9]*}} = and i32
; R1LS:         store ptr null, ptr %p

; Constructors come last: only the twins of R2 and R8 are attested.
; R2-LABEL: define internal void @tsan.phase_ctor(
; R2-NOT:     @reads_global
; R2-NOT:     @writes_global
; R2-NOT:     @fence_then_read
; R2-DAG:     call void @__tsan_phase_attest(i32 1, ptr @reads_stack,
; R2-DAG:     call void @__tsan_phase_attest(i32 1, ptr @reads_constant,
; R2-DAG:     call void @__tsan_phase_attest(i32 1, ptr @fence_only,
; R2:         ret void

; LEAK: warning: tsan phase guard refused: the whole-program record lists pend, but this unit hands its address to something other than atomics, its kind's pthread calls and loads and stores

; SELECTU: warning: tsan phase guard refused: the whole-program record lists pend, but this unit hands its address to something other than atomics, its kind's pthread calls and loads and stores

; PLAINU-LABEL: define void @reset(
; PLAINU-NOT:     tsan.single
; PLAINU:         %tsan.fs.noskip{{[0-9]*}} = and i32
; PLAINU:         store i64 0, ptr @pend

;--- r1.spec
exclude-all srv.a @0:4
park-atomic pend
lock-scoped jobs mx

;--- empty.spec
# AUTO

;--- ext.txt
# tsan-external-symbols v1

;--- r1.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i32, i32 }
%struct.two = type { i32, i32 }
@srv = global %struct.srv zeroinitializer, align 4
@other = global %struct.two zeroinitializer, align 4
@pend = global [2 x i64] zeroinitializer, align 8
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
; SimplifyCFG's shape for "if (c) srv.a = v; else srv.b = v;".
define void @sunk_excluded(i1 %c, i32 %v) sanitize_thread {
  %p = select i1 %c, ptr @srv, ptr getelementptr inbounds (i8, ptr @srv, i64 4)
  store i32 %v, ptr %p, align 4
  ret void
}
define void @sunk_plain(i1 %c, i32 %v) sanitize_thread {
  %p = select i1 %c, ptr @other, ptr getelementptr inbounds (i8, ptr @other, i64 4)
  store i32 %v, ptr %p, align 4
  ret void
}
define void @phi_park(i1 %c) sanitize_thread {
entry:
  br i1 %c, label %a, label %b
a:
  br label %join
b:
  br label %join
join:
  %p = phi ptr [ @pend, %a ], [ getelementptr inbounds (i8, ptr @pend, i64 8), %b ]
  store i64 0, ptr %p, align 8
  ret void
}
define void @lock_user(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret void
}
define i64 @atomic_user() sanitize_thread {
  %v = load atomic i64, ptr @pend acquire, align 8
  ret i64 %v
}

;--- r1ls.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
define void @select_lock_scoped(i1 %c) sanitize_thread {
  %p = select i1 %c, ptr @jobs, ptr getelementptr inbounds (i8, ptr @jobs, i64 8)
  store ptr null, ptr %p, align 8
  ret void
}
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
define void @clear_jobs() sanitize_thread {
  call void @llvm.memset.p0.i64(ptr @jobs, i8 0, i64 16, i1 false)
  ret void
}
define void @lock_user(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret void
}

;--- r2.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@name = global [32 x i8] zeroinitializer, align 16
@stamp = global i64 0, align 8
@shared = global i32 0, align 4
@lit = private unnamed_addr constant [7 x i8] c"worker\00", align 1
@go = internal global i64 0, align 8
; As LLVM declares them (InferFunctionAttrs): strlen does not capture.
declare i64 @strlen(ptr nocapture) nounwind
declare i64 @time(ptr) nounwind
declare i32 @pthread_create(ptr, ptr, ptr, ptr) nounwind
define void @starter(ptr %t) sanitize_thread {
  %a = call i32 @pthread_create(ptr %t, ptr null, ptr @reads_global, ptr null)
  %b = call i32 @pthread_create(ptr %t, ptr null, ptr @writes_global, ptr null)
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @reads_stack, ptr null)
  %d = call i32 @pthread_create(ptr %t, ptr null, ptr @reads_constant, ptr null)
  %e = call i32 @pthread_create(ptr %t, ptr null, ptr @fence_then_read, ptr null)
  %f = call i32 @pthread_create(ptr %t, ptr null, ptr @fence_only, ptr null)
  ret void
}
define ptr @reads_global(ptr %arg) sanitize_thread {
  %n = call i64 @strlen(ptr @name)
  store atomic i64 %n, ptr @go release, align 8
  ret ptr null
}
define ptr @writes_global(ptr %arg) sanitize_thread {
  %n = call i64 @time(ptr @stamp)
  store atomic i64 %n, ptr @go release, align 8
  ret ptr null
}
define ptr @reads_stack(ptr %arg) sanitize_thread {
  %buf = alloca [8 x i8], align 1
  store i8 0, ptr %buf, align 1
  %n = call i64 @strlen(ptr %buf)
  store atomic i64 %n, ptr @go release, align 8
  ret ptr null
}
define ptr @reads_constant(ptr %arg) sanitize_thread {
  %n = call i64 @strlen(ptr @lit)
  store atomic i64 %n, ptr @go release, align 8
  ret ptr null
}
define ptr @fence_then_read(ptr %arg) sanitize_thread {
  fence release
  %v = load i32, ptr @shared, align 4
  %w = sext i32 %v to i64
  store atomic i64 %w, ptr @go release, align 8
  ret ptr null
}
define ptr @fence_only(ptr %arg) sanitize_thread {
  store atomic i64 1, ptr @go release, align 8
  ret ptr null
}

;--- linked.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@pend = global i64 0, align 8
define i64 @spin() {
  %v = load atomic i64, ptr @pend acquire, align 8
  ret i64 %v
}
define void @reset() {
  store i64 0, ptr @pend, align 8
  ret void
}

;--- leak.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@pend = external global i64, align 8
declare void @take(ptr) nounwind
define void @leak() sanitize_thread {
  call void @take(ptr @pend)
  ret void
}

;--- plain.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@pend = external global i64, align 8
define void @reset() sanitize_thread {
  store i64 0, ptr @pend, align 8
  ret void
}

;--- select.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@pend = external global i64, align 8
define void @reset_either(i1 %c, ptr %q) sanitize_thread {
  %p = select i1 %c, ptr @pend, ptr %q
  store i64 0, ptr %p, align 8
  ret void
}
