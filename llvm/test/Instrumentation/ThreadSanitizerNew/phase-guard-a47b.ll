; Phase guard, the fixes for audit A47b (compiler delta at e4a2e067cf5d), each
; with an accepted twin.
; - H1, a stack buffer handed to strchr (or strtol's end pointer) is aliased by
;   what the call hands back; publishing that alias makes the buffer shared, so
;   the routine is not attested. The twin hands it only to strlen.
; - H3, a lock-scoped helper that returns another object than its list is
;   refused (the twin, returning its argument, is in phase-guard-redis-shapes).
; - H4, a lock-scoped slot read outside its mutex in a start region fails the
;   region; the twin reads it under the mutex.
; - M2 and M3, prctl and raise are no longer allowed in a start region.
; - M4, a weak start routine is not attested; its strong twin is.
; - M5, a global in a named section is not admitted; its twin is.
; - M7, a slot read through a nested GEP is a header too: an access through it
;   is refused even under the mutex, whose index it cannot prove.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/h1.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -S 2>&1 | FileCheck %s --check-prefix=H1 --implicit-check-not='phase guard refused'
; RUN: opt < %t/h3.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=H3
; RUN: opt < %t/h4.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S 2>&1 | FileCheck %s --check-prefix=H4 --implicit-check-not='phase guard refused'
; RUN: opt < %t/start.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -S 2>&1 | FileCheck %s --check-prefix=START --implicit-check-not='phase guard refused'
; RUN: opt < %t/section.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -S 2>&1 | FileCheck %s --check-prefix=SECTION --implicit-check-not='phase guard refused'
; RUN: opt < %t/m7.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/q.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=M7

; H1-LABEL: define internal void @tsan.phase_ctor(
; H1-NOT:     @leak_alias
; H1-NOT:     @leak_endptr
; H1:         call void @__tsan_phase_attest(i32 1, ptr @len_only,
; H1-NOT:     @leak_alias
; H1-NOT:     @leak_endptr
; H1:         ret void
; H3: warning: tsan phase guard refused: pick may return a pointer other than its lock-scoped argument
; H4-LABEL: define internal void @tsan.phase_ctor(
; H4-NOT:     @unlocked
; H4:         call void @__tsan_phase_attest(i32 1, ptr @locked,
; H4-NOT:     @unlocked
; H4:         ret void
; START-LABEL: define internal void @tsan.phase_ctor(
; START-NOT:     @by_prctl
; START-NOT:     @by_raise
; START-NOT:     @weak_worker
; START:         call void @__tsan_phase_attest(i32 1, ptr @strong_worker,
; START-NOT:     @by_prctl
; START-NOT:     @by_raise
; START-NOT:     @weak_worker
; START:         ret void
; SECTION-LABEL: define internal void @tsan.phase_ctor(
; SECTION-NOT:     @in_section
; SECTION:         call void @__tsan_phase_register(ptr @plain_flag, i64 1, i64 8, i64 8, i32 1)
; SECTION-NOT:     @in_section
; SECTION:         ret void
; M7: warning: tsan phase guard refused: peek_len: a lock-scoped list is touched outside its mutex

;--- empty.spec
# AUTO

;--- ls.spec
lock-scoped jobs mx
lock-scoped-helper pick 0

;--- q.spec
lock-scoped q mx

;--- h1.ll
; slot and go are admitted (atomic uses only). leak_alias publishes the strchr
; result into slot and then writes its buffer; leak_endptr does the same with
; strtol's end pointer; len_only only measures its buffer.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@slot = internal global ptr null, align 8
@go = internal global i32 0, align 4
declare ptr @strchr(ptr, i32) nounwind
declare i64 @strtol(ptr, ptr, i32) nounwind
declare i64 @strlen(ptr) nounwind
declare i32 @pthread_create(ptr, ptr, ptr, ptr) nounwind
define void @starter(ptr %t) sanitize_thread {
  %a = call i32 @pthread_create(ptr %t, ptr null, ptr @leak_alias, ptr null)
  %b = call i32 @pthread_create(ptr %t, ptr null, ptr @leak_endptr, ptr null)
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @len_only, ptr null)
  ret void
}
define ptr @leak_alias(ptr %arg) sanitize_thread {
  %buf = alloca [4 x i8], align 1
  store i8 97, ptr %buf, align 1
  %p = call ptr @strchr(ptr %buf, i32 58)
  store atomic ptr %p, ptr @slot monotonic, align 8
  %b2 = getelementptr inbounds i8, ptr %buf, i64 2
  store i8 88, ptr %b2, align 1
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define ptr @leak_endptr(ptr %arg) sanitize_thread {
  %buf = alloca [4 x i8], align 1
  %end = alloca ptr, align 8
  store i8 49, ptr %buf, align 1
  %n = call i64 @strtol(ptr %buf, ptr %end, i32 10)
  %e = load ptr, ptr %end, align 8
  store atomic ptr %e, ptr @slot monotonic, align 8
  %b2 = getelementptr inbounds i8, ptr %buf, i64 2
  store i8 88, ptr %b2, align 1
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define ptr @len_only(ptr %arg) sanitize_thread {
  %buf = alloca [4 x i8], align 1
  store i8 97, ptr %buf, align 1
  %n = call i64 @strlen(ptr %buf)
  %b2 = getelementptr inbounds i8, ptr %buf, i64 2
  store i8 88, ptr %b2, align 1
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}

;--- h3.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@fallback = global [24 x i8] zeroinitializer, align 8
define ptr @pick(ptr %l, ptr %j) sanitize_thread {
  ret ptr @fallback
}

;--- h4.ll
; mx is admitted (its kind's pthread calls only), go too. locked reads the
; slot under the mutex before its first release; unlocked reads it bare.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
@go = internal global i32 0, align 4
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare i32 @pthread_create(ptr, ptr, ptr, ptr) nounwind
define void @starter(ptr %t) sanitize_thread {
  %a = call i32 @pthread_create(ptr %t, ptr null, ptr @locked, ptr null)
  %b = call i32 @pthread_create(ptr %t, ptr null, ptr @unlocked, ptr null)
  ret void
}
define ptr @locked(ptr %arg) sanitize_thread {
  %r0 = call i32 @pthread_mutex_lock(ptr @mx)
  %s = load ptr, ptr @jobs, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr @mx)
  ret ptr %arg
}
define ptr @unlocked(ptr %arg) sanitize_thread {
  %s = load ptr, ptr @jobs, align 8
  store atomic i32 1, ptr @go release, align 4
  ret ptr %arg
}

;--- start.ll
; Four routines whose regions pass but for one thing each: prctl (A47b M2),
; raise (M3), and a weak definition (M4) against its strong twin.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@go = internal global i32 0, align 4
declare i32 @prctl(i32, ...) nounwind
declare i32 @raise(i32) nounwind
declare i32 @pthread_create(ptr, ptr, ptr, ptr) nounwind
define void @starter(ptr %t) sanitize_thread {
  %a = call i32 @pthread_create(ptr %t, ptr null, ptr @by_prctl, ptr null)
  %b = call i32 @pthread_create(ptr %t, ptr null, ptr @by_raise, ptr null)
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @weak_worker, ptr null)
  %d = call i32 @pthread_create(ptr %t, ptr null, ptr @strong_worker, ptr null)
  ret void
}
define ptr @by_prctl(ptr %arg) sanitize_thread {
  %r = call i32 (i32, ...) @prctl(i32 15, i64 0)
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define ptr @by_raise(ptr %arg) sanitize_thread {
  %r = call i32 @raise(i32 10)
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define weak ptr @weak_worker(ptr %arg) sanitize_thread {
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define ptr @strong_worker(ptr %arg) sanitize_thread {
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}

;--- section.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@in_section = internal global i64 0, section "flags", align 8
@plain_flag = internal global i64 0, align 8
define i64 @spin() sanitize_thread {
  %a = load atomic i64, ptr @in_section acquire, align 8
  %b = load atomic i64, ptr @plain_flag acquire, align 8
  %s = add i64 %a, %b
  ret i64 %s
}

;--- m7.ll
; q's elements hold the list at offset 8: InstCombine's nested GEP reaches it.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.s = type { i64, ptr }
%struct.list = type { ptr, ptr, i64 }
@q = internal global [2 x %struct.s] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
define i64 @peek_len(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %e = getelementptr inbounds [2 x %struct.s], ptr @q, i64 0, i64 %t
  %slot = getelementptr inbounds i8, ptr %e, i64 8
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %l = load ptr, ptr %slot, align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret i64 %n
}
