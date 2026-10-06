; Phase guard: shapes from Redis 7.0.15's ANNOTATED build (4 Oct), each
; accepted where the guard's argument holds, with a twin that differs in the
; one thing the argument needs and is refused.
; - Escapes of other members (field-addressing premise, restated after A45b
;   M7): a member's address that escapes reaches only that member, so one
;   below an excluded member is accepted; the object's own address, or one
;   inside the excluded member, is refused.
; - A lock-scoped helper that returns its list (listAddNodeTail): accepted;
;   its result is a header, so using it outside the mutex is refused.
; - A startup helper's stack buffer handed to a library call that keeps no
;   pointer but is declared without nocapture (sched_setaffinity): accepted;
;   a buffer whose address is stored elsewhere is not its own stack.
; - A startup helper that parses with glibc's C23 strtoul and isdigit
;   (__isoc23_strtoul, __ctype_b_loc and two loads through it: libc's own
;   tables): accepted; reading a table the program keeps is refused.
; - setcpuaffinity's walk over its argument: reads through a phi of the
;   argument and a strchr result, and through the end pointer strtoul stores
;   in a stack slot; all point into the argument, whose call the start region
;   latches when it may be shared: accepted. A slot that once held a global's
;   address, a global handed to strlen, and a copy from a global are refused.
; - A thread title read from a lookup table (the switch SimplifyCFG made of
;   redis_set_thread_title: a load from @switch.table.*, or llvm.load.relative
;   once RelLookupTableConverter has run): constant data, so the start routine
;   is attested; a table naming a writable buffer is not.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/escape-below.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/srv.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=BELOW --allow-empty
; RUN: opt < %t/escape-base.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/srv.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=BASE
; RUN: opt < %t/escape-inside.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/srv.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=INSIDE
; RUN: opt < %t/helper-returns.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S 2>&1 | FileCheck %s --check-prefix=RETURNS --implicit-check-not='phase guard refused'
; RUN: opt < %t/result-outside.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=OUTSIDE
; RUN: opt < %t/helper-stack.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=STACK --allow-empty
; RUN: opt < %t/helper-escaped.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ESCAPED
; RUN: opt < %t/helper-parse.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PARSE --allow-empty
; RUN: opt < %t/helper-foreign.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=FOREIGN
; RUN: opt < %t/helper-walk.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=WALK --allow-empty
; RUN: opt < %t/helper-slot.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=SLOT
; RUN: opt < %t/helper-strlen.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=STRLEN
; RUN: opt < %t/helper-copy.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=COPY
; RUN: opt < %t/title.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -S 2>&1 | FileCheck %s --check-prefix=TITLE --implicit-check-not='phase guard refused'

; BELOW-NOT: phase guard refused
; BASE: warning: tsan phase guard refused: the address of excluded srv.shutdown is passed to take_address
; INSIDE: warning: tsan phase guard refused: the address of excluded srv.logfile is passed to take_address
; RETURNS-LABEL: define void @submit(
; RETURNS:         call void @__tsan_phase_ls_write(ptr %lenp, i64 8)
; OUTSIDE: warning: tsan phase guard refused: submit: a lock-scoped list is touched outside its mutex
; STACK-NOT: phase guard refused
; ESCAPED: warning: tsan phase guard refused: startup helper setAffinity writes memory that is not its stack
; PARSE-NOT: phase guard refused
; FOREIGN: warning: tsan phase guard refused: startup helper setAffinity reads memory that is not its own
; WALK-NOT: phase guard refused
; SLOT: warning: tsan phase guard refused: startup helper setAffinity reads memory that is not its own
; STRLEN: warning: tsan phase guard refused: startup helper setAffinity passes memory that is not its own to strlen
; COPY: warning: tsan phase guard refused: startup helper setAffinity copies to or from memory that is not its own
; Only the routines whose tables name constants are attested.
; TITLE-LABEL: define internal void @tsan.phase_ctor(
; TITLE-NOT:     @titled_writable
; TITLE-DAG:     call void @__tsan_phase_attest(i32 1, ptr @titled,
; TITLE-DAG:     call void @__tsan_phase_attest(i32 1, ptr @titled_rel,
; TITLE-NOT:     @titled_writable
; TITLE:         ret void

;--- srv.spec
exclude-all srv.shutdown @4:4
exclude-writes srv.logfile @24:8

;--- ls.spec
lock-scoped jobs mx
lock-scoped-helper listAddNodeTail 0

;--- aff.spec
startup-helper setAffinity

;--- empty.spec
# AUTO

;--- escape-below.ll
; srv = { i32 @0, i32 @4 shutdown, i32 @8, i32 @12, ..., ptr @24 logfile }:
; the address of the member at 12 escapes, below logfile.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i32, i32, i32, i32, i32, i32, ptr, i32, i32, ptr }
@srv = external global %struct.srv, align 8
declare void @take_address(ptr) nounwind
define void @leak() sanitize_thread {
  call void @take_address(ptr getelementptr inbounds (i8, ptr @srv, i64 12))
  ret void
}

;--- escape-base.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i32, i32, i32, i32, i32, i32, ptr, i32, i32, ptr }
@srv = external global %struct.srv, align 8
declare void @take_address(ptr) nounwind
define void @leak() sanitize_thread {
  call void @take_address(ptr @srv)
  ret void
}

;--- escape-inside.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i32, i32, i32, i32, i32, i32, ptr, i32, i32, ptr }
@srv = external global %struct.srv, align 8
declare void @take_address(ptr) nounwind
define void @leak() sanitize_thread {
  call void @take_address(ptr getelementptr inbounds (i8, ptr @srv, i64 28))
  ret void
}

;--- helper-returns.ll
; listAddNodeTail returns the list it is given; the caller uses the result
; under the mutex.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
define ptr @listAddNodeTail(ptr %list, ptr %v) sanitize_thread {
  store ptr %v, ptr %list, align 8
  ret ptr %list
}
define void @submit(i64 %t, ptr %job) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %l = load ptr, ptr %slot, align 8
  %r = call ptr @listAddNodeTail(ptr %l, ptr %job)
  %lenp = getelementptr inbounds %struct.list, ptr %r, i64 0, i32 2
  store i64 1, ptr %lenp, align 8
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  ret void
}

;--- result-outside.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.list = type { ptr, ptr, i64 }
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare ptr @listAddNodeTail(ptr, ptr) nounwind
define void @submit(i64 %t, ptr %job) sanitize_thread {
  %m = getelementptr inbounds [2 x [40 x i8]], ptr @mx, i64 0, i64 %t
  %slot = getelementptr inbounds [2 x ptr], ptr @jobs, i64 0, i64 %t
  %r0 = call i32 @pthread_mutex_lock(ptr %m)
  %l = load ptr, ptr %slot, align 8
  %r = call ptr @listAddNodeTail(ptr %l, ptr %job)
  %r1 = call i32 @pthread_mutex_unlock(ptr %m)
  %lenp = getelementptr inbounds %struct.list, ptr %r, i64 0, i32 2
  store i64 1, ptr %lenp, align 8
  ret void
}

;--- helper-stack.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
declare i32 @sched_setaffinity(i32, i64, ptr) nounwind
define void @setAffinity(ptr %cpus) sanitize_thread {
  %set = alloca [128 x i8], align 8
  store i8 1, ptr %set, align 8
  %r = call i32 @sched_setaffinity(i32 0, i64 128, ptr %set)
  ret void
}

;--- helper-escaped.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
declare i32 @sched_setaffinity(i32, i64, ptr) nounwind
define void @setAffinity(ptr %cpus, ptr %out) sanitize_thread {
  %set = alloca [128 x i8], align 8
  %keep = alloca ptr, align 8
  store ptr %set, ptr %keep, align 8
  store i8 1, ptr %set, align 8
  %r = call i32 @sched_setaffinity(i32 0, i64 128, ptr %set)
  ret void
}

;--- helper-parse.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
declare i64 @__isoc23_strtoul(ptr, ptr, i32) nounwind
declare ptr @__ctype_b_loc() nounwind readnone
define void @setAffinity(ptr %cpus) sanitize_thread {
  %end = alloca ptr, align 8
  store ptr null, ptr %end, align 8
  %tab = call ptr @__ctype_b_loc()
  %t = load ptr, ptr %tab, align 8
  %c = load i8, ptr %cpus, align 1
  %i = zext i8 %c to i64
  %e = getelementptr inbounds i16, ptr %t, i64 %i
  %bits = load i16, ptr %e, align 2
  %n = call i64 @__isoc23_strtoul(ptr %cpus, ptr %end, i32 10)
  ret void
}

;--- helper-foreign.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@tablep = global ptr null, align 8
define void @setAffinity(ptr %cpus) sanitize_thread {
  %t = load ptr, ptr @tablep, align 8
  %bits = load i16, ptr %t, align 2
  ret void
}

;--- helper-walk.ll
; setcpuaffinity, -O2: q walks the list through strchr; strtoul leaves its end
; in a stack slot, read back and dereferenced.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
declare ptr @strchr(ptr, i32) nounwind readonly
declare i64 @__isoc23_strtoul(ptr, ptr, i32) nounwind
define void @setAffinity(ptr %cpulist) sanitize_thread {
entry:
  %end = alloca ptr, align 8
  store ptr null, ptr %end, align 8
  br label %loop
loop:
  %q = phi ptr [ %cpulist, %entry ], [ %next, %loop ]
  %c = load i8, ptr %q, align 1
  %n = call i64 @__isoc23_strtoul(ptr %q, ptr %end, i32 10)
  %e = load ptr, ptr %end, align 8
  %ec = load i8, ptr %e, align 1
  %hit = call ptr @strchr(ptr %q, i32 44)
  %next = getelementptr inbounds i8, ptr %hit, i64 1
  %more = icmp ne ptr %hit, null
  br i1 %more, label %loop, label %done
done:
  ret void
}

;--- helper-slot.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@shared = global [8 x i8] zeroinitializer, align 1
define void @setAffinity(ptr %cpulist) sanitize_thread {
  %end = alloca ptr, align 8
  store ptr @shared, ptr %end, align 8
  %e = load ptr, ptr %end, align 8
  %ec = load i8, ptr %e, align 1
  ret void
}

;--- helper-strlen.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@shared = global [8 x i8] zeroinitializer, align 1
declare i64 @strlen(ptr nocapture) nounwind
define void @setAffinity(ptr %cpulist) sanitize_thread {
  %n = call i64 @strlen(ptr @shared)
  ret void
}

;--- helper-copy.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@shared = global [8 x i8] zeroinitializer, align 1
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
define void @setAffinity(ptr %cpulist) sanitize_thread {
  %buf = alloca [8 x i8], align 1
  call void @llvm.memcpy.p0.p0.i64(ptr %buf, ptr @shared, i64 8, i1 false)
  ret void
}

;--- title.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@.str.a = private unnamed_addr constant [8 x i8] c"bio_one\00", align 1
@.str.b = private unnamed_addr constant [8 x i8] c"bio_two\00", align 1
@reltable = private unnamed_addr constant [2 x i32] [i32 trunc (i64 sub (i64 ptrtoint (ptr @.str.a to i64), i64 ptrtoint (ptr @reltable to i64)) to i32), i32 trunc (i64 sub (i64 ptrtoint (ptr @.str.b to i64), i64 ptrtoint (ptr @reltable to i64)) to i32)], align 4
@name = global [8 x i8] zeroinitializer, align 1
@reltable.w = private unnamed_addr constant [2 x i32] [i32 trunc (i64 sub (i64 ptrtoint (ptr @.str.a to i64), i64 ptrtoint (ptr @reltable.w to i64)) to i32), i32 trunc (i64 sub (i64 ptrtoint (ptr @name to i64), i64 ptrtoint (ptr @reltable.w to i64)) to i32)], align 4
@switch.table = private unnamed_addr constant [2 x ptr] [ptr @.str.a, ptr @.str.b], align 8
@go = internal global i64 0, align 8
declare i64 @pthread_self() nounwind
declare i32 @pthread_setname_np(i64, ptr) nounwind
declare ptr @llvm.load.relative.i64(ptr, i64)
declare i32 @pthread_create(ptr, ptr, ptr, ptr) nounwind
define void @starter(ptr %t) sanitize_thread {
  %a = call i32 @pthread_create(ptr %t, ptr null, ptr @titled, ptr null)
  %b = call i32 @pthread_create(ptr %t, ptr null, ptr @titled_writable, ptr null)
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @titled_rel, ptr null)
  ret void
}
define ptr @titled(ptr %arg) sanitize_thread {
  %k = ptrtoint ptr %arg to i64
  %gep = getelementptr inbounds [2 x ptr], ptr @switch.table, i64 0, i64 %k
  %name = load ptr, ptr %gep, align 8
  %self = call i64 @pthread_self()
  %r = call i32 @pthread_setname_np(i64 %self, ptr %name)
  store atomic i64 1, ptr @go release, align 8
  ret ptr null
}
define ptr @titled_rel(ptr %arg) sanitize_thread {
  %k = ptrtoint ptr %arg to i64
  %off = shl i64 %k, 2
  %name = call ptr @llvm.load.relative.i64(ptr @reltable, i64 %off)
  %self = call i64 @pthread_self()
  %r = call i32 @pthread_setname_np(i64 %self, ptr %name)
  store atomic i64 1, ptr @go release, align 8
  ret ptr null
}
define ptr @titled_writable(ptr %arg) sanitize_thread {
  %k = ptrtoint ptr %arg to i64
  %off = shl i64 %k, 2
  %name = call ptr @llvm.load.relative.i64(ptr @reltable.w, i64 %off)
  %self = call i64 @pthread_self()
  %r = call i32 @pthread_setname_np(i64 %self, ptr %name)
  store atomic i64 1, ptr @go release, align 8
  ret ptr null
}
