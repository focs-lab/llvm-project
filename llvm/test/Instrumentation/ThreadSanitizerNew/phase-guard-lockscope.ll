; Phase guard, the lock scope after audit A45b (H4, R4). A lock-scoped global
; is touched only under its mutex, and the pass must prove that for the global
; (slots), for the lists loaded from it (headers) and for the lock set itself.
; Each refusal has an accepted twin in good.ll, which differs from it in the
; one thing the refusal names.
; - Slots: the global's address reaches only loads and stores (a call refuses);
;   a slot gets null or a fresh allocation used for nothing else (an alias
;   kept beside it refuses); a pointer slot is read only as a pointer.
; - Fresh: a spec "fresh" function returns null or an allocation it keeps no
;   other pointer to, checked where it is defined.
; - Headers: loads, stores, atomics through it, comparisons and declared
;   helpers only (ptrtoint refuses).
; - Lock set: an unlock at an index not provably different from the lock's
;   kills it (a volatile copy of the index); so does a call to a function that
;   may return with the mutex released, and any call leaving the module when
;   such a function can be entered from outside. A function that unlocks only
;   what it locked itself does not kill it, nor does an unlock of a constant
;   index other than the held one.
; - The mutex: static, and a default one (an error-checking mutex returns from
;   a second lock without taking it).
; - Element indices (A60 H1): the lock-scoped global and the mutex are arrays
;   (or one mutex), so an index names one element however the address is
;   spelled. A struct of two mutexes (mx-pair), or a struct of two lists
;   (jobs-struct), each derived from good.ll by its global's type alone,
;   refuses. A struct of two lists read through a typed field GEP under the
;   mutex element of the same number (jobs-field: field 1 under mx[1]) refuses,
;   since the whole struct is element 0; the code before the fix read the field
;   index as the element and accepted it. Its byte twin (jobs-byte: the list at
;   byte 8 under mx[0]) is element 0 under mx[0] and is accepted.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/good.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S 2>&1 | FileCheck %s --check-prefix=GOOD --implicit-check-not='phase guard refused'
; RUN: opt < %t/good-const.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S 2>&1 | FileCheck %s --check-prefix=CONST --implicit-check-not='phase guard refused'
; RUN: opt < %t/fresh-good.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S 2>&1 | FileCheck %s --check-prefix=FRESHGOOD --implicit-check-not='phase guard refused'
; RUN: opt < %t/fresh-bad.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=FRESHBAD
; RUN: opt < %t/slot-arg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=SLOTARG
; RUN: opt < %t/alias.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ALIAS
; RUN: opt < %t/as-int.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ASINT
; RUN: opt < %t/ptrtoint.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PTRTOINT
; RUN: opt < %t/vol-index.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=VOLIDX
; RUN: opt < %t/callee.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=CALLEE
; RUN: opt < %t/callback.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=CALLBACK
; RUN: opt < %t/callback-static.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S 2>&1 | FileCheck %s --check-prefix=CBSTATIC --implicit-check-not='phase guard refused'
; RUN: opt < %t/errorcheck.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERRCHK
; RUN: sed -e 's/^@mx = internal global \[2 x \[40 x i8\]\]/@mx = internal global %%struct.pair/' %t/good.ll > %t/mx-pair.ll
; RUN: not diff %t/good.ll %t/mx-pair.ll > /dev/null
; RUN: opt < %t/mx-pair.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=MXPAIR
; RUN: sed -e 's/^@jobs = internal global \[2 x ptr\]/@jobs = internal global %%struct.jp/' %t/good.ll > %t/jobs-struct.ll
; RUN: not diff %t/good.ll %t/jobs-struct.ll > /dev/null
; RUN: opt < %t/jobs-struct.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=JOBSSTRUCT
; RUN: opt < %t/jobs-field.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=JOBSFIELD
; RUN: opt < %t/jobs-byte.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S 2>&1 | FileCheck %s --check-prefix=JOBSBYTE --implicit-check-not='phase guard refused'
; RUN: opt < %t/mx-extern.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=MXEXTERN

; good.ll: the fresh list goes into its slot; under the mutex, the header is
; read through the lock-scoped entries after a call that leaves the module and
; after a call to a function that locks and unlocks its own element.
; good-const.ll: and after an unlock of another constant element (in a module
; of its own: that function releases a lock it did not take, and could be
; entered from outside).
; GOOD-LABEL: define void @init(
; GOOD:         store ptr %l, ptr %slot
; GOOD-LABEL: define i64 @after_external(
; GOOD:         call void @listAddNodeTail(
; GOOD:         call void @__tsan_phase_ls_read(ptr %lenp, i64 8)
; GOOD-LABEL: define i64 @after_balanced(
; GOOD:         {{call|invoke}} i64 @count_of(
; GOOD:         call void @__tsan_phase_ls_read(ptr %lenp, i64 8)
; CONST-LABEL: define i64 @other_constant(
; CONST:         call i32 @pthread_mutex_unlock(ptr getelementptr
; CONST:         call void @__tsan_phase_ls_read(ptr %lenp, i64 8)
; FRESHGOOD-LABEL: define ptr @listCreate(

; FRESHBAD: warning: tsan phase guard refused: fresh listCreate may return memory another pointer refers to
; SLOTARG: warning: tsan phase guard refused: the address of lock-scoped jobs is passed to clear_slot
; ALIAS: warning: tsan phase guard refused: init: a slot of lock-scoped jobs gets a pointer other than null or a fresh allocation used for nothing else
; ASINT: warning: tsan phase guard refused: peek: lock-scoped jobs is loaded as something other than a pointer
; PTRTOINT: warning: tsan phase guard refused: leak: a lock-scoped list's address escapes through ptrtoint
; VOLIDX: warning: tsan phase guard refused: other_index: a lock-scoped list is touched outside its mutex
; CALLEE: warning: tsan phase guard refused: after_drop: a lock-scoped list is touched outside its mutex
; CALLBACK: warning: tsan phase guard refused: after_external: a lock-scoped list is touched outside its mutex
; CBSTATIC-LABEL: define i64 @after_external(
; CBSTATIC:         call void @__tsan_phase_ls_read(ptr %lenp, i64 8)
; ERRCHK: warning: tsan phase guard refused: the mutex mx of a lock-scoped global is not a default mutex
; MXPAIR: warning: tsan phase guard refused: the mutex mx of lock-scoped jobs is not one pthread_mutex_t or an array of them
; JOBSSTRUCT: warning: tsan phase guard refused: {{.*}}: a lock-scoped list is {{touched|passed}} outside its mutex
; JOBSFIELD: warning: tsan phase guard refused: peek: a lock-scoped list is touched outside its mutex
; JOBSBYTE-LABEL: define i64 @peek(
; JOBSBYTE:         call void @__tsan_phase_ls_read(ptr getelementptr inbounds (i8, ptr @jobs, i64 8), i64 8)
; JOBSBYTE:         call void @__tsan_phase_ls_read(ptr %lenp, i64 8)
; MXEXTERN: warning: tsan phase guard refused: the mutex mx of lock-scoped jobs is not static: other modules could unlock it

;--- ls.spec
lock-scoped jobs mx
lock-scoped-helper listAddNodeTail 0
fresh listCreate

;--- good.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
; Unused here; the H1 twins give jobs or mx these types.
%struct.jp = type { ptr, ptr }
%struct.pair = type { [40 x i8], [40 x i8] }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_init(ptr, ptr) nounwind
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare ptr @listCreate() nounwind
declare void @listAddNodeTail(ptr, ptr) nounwind
define void @init(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %r = call i32 @pthread_mutex_init(ptr %m, ptr null)
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %l = call ptr @listCreate()
  store ptr %l, ptr %slot, align 8
  ret void
}
define i64 @after_external(i64 %t, ptr %job) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %l = load ptr, ptr %slot, align 8
  call void @listAddNodeTail(ptr %l, ptr %job)
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret i64 %n
}
define internal i64 @count_of(i64 %u) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %u
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %u
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %l = load ptr, ptr %slot, align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret i64 %n
}
define i64 @after_balanced(i64 %t, i64 %u) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %c = call i64 @count_of(i64 %u)
  %l = load ptr, ptr %slot, align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  %s = add i64 %n, %c
  ret i64 %s
}

;--- good-const.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
define i64 @other_constant() sanitize_thread {
  %r0 = call i32 @pthread_mutex_lock(ptr @mx)
  %r1 = call i32 @pthread_mutex_unlock(ptr getelementptr inbounds ([2 x [40 x i8]], ptr @mx, i64 0, i64 1))
  %l = load ptr, ptr @jobs, align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r2 = call i32 @pthread_mutex_unlock(ptr @mx)
  ret i64 %n
}

;--- fresh-good.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
declare ptr @malloc(i64) nounwind
declare i64 @malloc_usable_size(ptr) nounwind
define internal ptr @zmalloc(i64 %n) {
  %p = call ptr @malloc(i64 %n)
  %z = icmp eq ptr %p, null
  br i1 %z, label %out, label %ok
ok:
  %s = call i64 @malloc_usable_size(ptr %p)
  br label %out
out:
  ret ptr %p
}
define ptr @listCreate() sanitize_thread {
entry:
  %l = call ptr @zmalloc(i64 24)
  %z = icmp eq ptr %l, null
  br i1 %z, label %out, label %init
init:
  store ptr null, ptr %l, align 8
  %tail = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 1
  store ptr null, ptr %tail, align 8
  %len = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  store i64 0, ptr %len, align 8
  br label %out
out:
  %r = phi ptr [ null, %entry ], [ %l, %init ]
  ret ptr %r
}

;--- fresh-bad.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@last = global ptr null, align 8
declare ptr @malloc(i64) nounwind
define ptr @listCreate() sanitize_thread {
  %l = call ptr @malloc(i64 24)
  store ptr %l, ptr @last, align 8
  ret ptr %l
}

;--- slot-arg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
define internal void @clear_slot(ptr %s) sanitize_thread {
  store ptr null, ptr %s, align 8
  ret void
}
define void @reset(i64 %t) sanitize_thread {
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  call void @clear_slot(ptr %slot)
  ret void
}

;--- alias.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
@cur = global ptr null, align 8
declare ptr @listCreate() nounwind
define void @init(i64 %t) sanitize_thread {
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %l = call ptr @listCreate()
  store ptr %l, ptr %slot, align 8
  store ptr %l, ptr @cur, align 8
  ret void
}

;--- as-int.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
define i64 @peek(i64 %t) sanitize_thread {
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %v = load i64, ptr %slot, align 8
  ret i64 %v
}

;--- ptrtoint.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
@kept = global i64 0, align 8
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
define void @leak(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %l = load ptr, ptr %slot, align 8
  %i = ptrtoint ptr %l to i64
  store i64 %i, ptr @kept, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret void
}

;--- vol-index.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
define i64 @other_index(i64 %t) sanitize_thread {
  %tv.addr = alloca i64, align 8
  store volatile i64 %t, ptr %tv.addr, align 8
  %tv = load volatile i64, ptr %tv.addr, align 8
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %mv = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %tv
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %r1 = call i32 @pthread_mutex_unlock(ptr %mv)
  %l = load ptr, ptr %slot, align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  ret i64 %n
}

;--- callee.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
define internal void @drop(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  ret void
}
define i64 @after_drop(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  call void @drop(i64 %t)
  %l = load ptr, ptr %slot, align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  ret i64 %n
}

;--- callback.ll
; unlock_job has external linkage: listAddNodeTail may call it back.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare void @listAddNodeTail(ptr, ptr) nounwind
define void @unlock_job(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  ret void
}
define i64 @after_external(i64 %t, ptr %job) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %l = load ptr, ptr %slot, align 8
  call void @listAddNodeTail(ptr %l, ptr %job)
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret i64 %n
}

;--- callback-static.ll
; The twin: unlock_job is static and called nowhere, so nothing outside the
; module can enter it.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare void @listAddNodeTail(ptr, ptr) nounwind
define internal void @unlock_job(i64 %t) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %r = call i32 @pthread_mutex_unlock(ptr %m)
  ret void
}
define i64 @after_external(i64 %t, ptr %job) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %l = load ptr, ptr %slot, align 8
  call void @listAddNodeTail(ptr %l, ptr %job)
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret i64 %n
}

;--- errorcheck.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
@attr = internal global [4 x i8] zeroinitializer, align 4
declare i32 @pthread_mutex_init(ptr, ptr) nounwind
define void @init() sanitize_thread {
  %r = call i32 @pthread_mutex_init(ptr @mx, ptr @attr)
  store ptr null, ptr @jobs, align 8
  ret void
}

;--- mx-extern.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = global [2 x [40 x i8]] zeroinitializer, align 16
define void @init() sanitize_thread {
  store ptr null, ptr @jobs, align 8
  ret void
}

;--- jobs-field.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
%struct.jp = type { ptr, ptr }
@jobs = internal global %struct.jp zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare ptr @listCreate() nounwind
define void @init() sanitize_thread {
  %l = call ptr @listCreate()
  store ptr %l, ptr getelementptr inbounds (%struct.jp, ptr @jobs, i64 0, i32 1), align 8
  ret void
}
define i64 @peek() sanitize_thread {
  %r0 = call i32 @pthread_mutex_lock(ptr getelementptr inbounds ([2 x [40 x i8]], ptr @mx, i64 0, i64 1))
  %l = load ptr, ptr getelementptr inbounds (%struct.jp, ptr @jobs, i64 0, i32 1), align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr getelementptr inbounds ([2 x [40 x i8]], ptr @mx, i64 0, i64 1))
  ret i64 %n
}

;--- jobs-byte.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
%struct.jp = type { ptr, ptr }
@jobs = internal global %struct.jp zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare ptr @listCreate() nounwind
define void @init() sanitize_thread {
  %l = call ptr @listCreate()
  store ptr %l, ptr getelementptr inbounds (i8, ptr @jobs, i64 8), align 8
  ret void
}
define i64 @peek() sanitize_thread {
  %r0 = call i32 @pthread_mutex_lock(ptr @mx)
  %l = load ptr, ptr getelementptr inbounds (i8, ptr @jobs, i64 8), align 8
  %lenp = getelementptr inbounds %struct.list, ptr %l, i64 0, i32 2
  %n = load i64, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr @mx)
  ret i64 %n
}
