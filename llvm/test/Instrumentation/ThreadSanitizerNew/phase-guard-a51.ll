; Phase guard: the compiler findings of audit A51, each with a twin.
; - H1 - an array a unit declares without a bound ([0 x i64]) is excluded at
;   every offset: other's constant-index store keeps its check in front of
;   the skip (noskip), while the same store to an unlisted unbounded array
;   is skippable (the twin). A member path on such a declaration refuses.
; - H2 - a lock-scoped global's address in a config table refuses; an
;   excluded member's there is accepted (phase-guard-config-table.ll).
; - M1 - a value the table's module forms without a compared load (pieces
;   joined in a loop) is compared where it leaves: stored, passed, returned;
;   a call's result is compared too. A judged member pointer passed to a
;   helper of the module is not (the twin). Inline asm with a result
;   refuses.
; - L3 - a function of the program named tsan.phase_latch_if refuses.
; - L4 - a member pointer passed to a linkonce_odr function refuses.
; - L5 - with no top-level member known (a nested path, no debug info), an
;   address at or below the member in any element may reach it: element 1's
;   refuses, an address above the member in element 1 does not.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/h1.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/h1.spec -S 2>&1 | FileCheck %s --check-prefix=H1 --implicit-check-not='phase guard refused'
; RUN: opt < %t/h1m.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/h1m.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=H1M
; RUN: opt < %t/h2.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/h2.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=H2
; RUN: opt < %t/m1.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S 2>&1 | FileCheck %s --check-prefix=M1 --implicit-check-not='phase guard refused'
; RUN: opt < %t/asm.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ASM
; RUN: opt < %t/l3.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=L3
; RUN: opt < %t/l4.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=L4
; RUN: opt < %t/l5.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/l5.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=L5

; H1-LABEL: define void @other(
; H1:         %tsan.fs.noskip{{[0-9]*}} = and i32
; H1:         store i64 0, ptr getelementptr inbounds ([0 x i64], ptr @X, i64 0, i64 2)
; H1-LABEL: define void @other_twin(
; H1:         tsan.single{{[0-9]*}} = and i32
; H1:         store i64 0, ptr getelementptr inbounds ([0 x i64], ptr @Y, i64 0, i64 2)

; H1M: warning: tsan phase guard refused: S is an array this unit does not bound, so its elements' .f cannot be counted here

; H2: warning: tsan phase guard refused: the address of lock-scoped jobs is in a config table, where only an excluded member's address may be

; M1:          remark: tsan phase guard: config-table static_configs: {{[0-9]+}} loaded or rebuilt values compared with the excluded addresses at run time, and {{[1-9][0-9]*}} where they leave (stores, calls, returns)
; M1-LABEL: define void @join(
; M1:           %v = or i64 %acc, %sh
; M1:           [[I:%.*]] = sub i64 %v, ptrtoint (ptr @srv to i64)
; M1:           call void @tsan.phase_latch_if(
; M1-NEXT:      store i64 %v, ptr @word, align 8
; M1-LABEL: define i64 @pass_and_return(
; M1:           sub i64 %x, ptrtoint (ptr @srv to i64)
; M1:           call void @tsan.phase_latch_if(
; M1-NEXT:      call void @ext(i64 %x)
; M1:           sub i64 %x, ptrtoint (ptr @srv to i64)
; M1:           call void @tsan.phase_latch_if(
; M1-NEXT:      ret i64 %x
; M1-LABEL: define ptr @result(
; M1:           %r = call ptr @get()
; M1-NEXT:      ptrtoint ptr %r to i64
; M1-LABEL: define void @setter(
; M1:           %mp = load ptr, ptr %f, align 8
; M1-NOT:       ptrtoint ptr %mp
; M1:           call void @store_through(ptr %mp, ptr %v)

; ASM: warning: tsan phase guard refused: rd: inline asm in the module of config-table static_configs (the run-time compare cannot see it)

; L3: warning: tsan phase guard refused: the name tsan.phase_latch_if is taken by the program; the config-table compare needs it

; L4: warning: tsan phase guard refused: setter: the member-pointer field of static_configs holds a member pointer that is passed to a replaceable definition, store_through

; L5: warning: tsan phase guard refused: the address of excluded arr.a.b escapes through slot; the guard is turned off at run time
; L5-NOT: phase guard refused

;--- h1.spec
exclude-all X

;--- h1.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@X = external global [0 x i64], align 8
@Y = external global [0 x i64], align 8
define void @other() sanitize_thread {
  store i64 0, ptr getelementptr inbounds ([0 x i64], ptr @X, i64 0, i64 2), align 8
  ret void
}
define void @other_twin() sanitize_thread {
  store i64 0, ptr getelementptr inbounds ([0 x i64], ptr @Y, i64 0, i64 2), align 8
  ret void
}

;--- h1m.spec
exclude-writes S.f @8:8

;--- h1m.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.s = type { i64, i64 }
@S = external global [0 x %struct.s], align 8
define void @f() sanitize_thread {
  store i64 0, ptr getelementptr inbounds (i8, ptr @S, i64 8), align 8
  ret void
}

;--- h2.spec
lock-scoped jobs jobs_mutex
config-table table @16

;--- h2.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.entry = type { ptr, i64, ptr }
%union.pthread_mutex_t = type { [5 x i64] }
@jobs = internal global ptr null, align 8
@jobs_mutex = internal global %union.pthread_mutex_t zeroinitializer, align 8
@.name = private constant [5 x i8] c"jobs\00"
@table = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr @jobs }], align 8
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
define void @push(ptr %l) sanitize_thread {
  %r = call i32 @pthread_mutex_lock(ptr @jobs_mutex)
  %j = load ptr, ptr @jobs, align 8
  %u = call i32 @pthread_mutex_unlock(ptr @jobs_mutex)
  ret void
}

;--- cfg.spec
exclude-writes srv.cpulist @8:8
config-table static_configs @16

;--- m1.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@word = global i64 0, align 8
declare void @ext(i64)
declare ptr @get()
; The field's bytes read one by one and joined in a loop: each or sees one
; piece behind a phi, so the pieces rule does not fire; the store compares.
define void @join(ptr %b, i64 %n) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %v, %loop ]
  %p = getelementptr inbounds i8, ptr %b, i64 %i
  %c = load i8, ptr %p, align 1
  %z = zext i8 %c to i64
  %s8 = shl i64 %i, 3
  %sh = shl i64 %z, %s8
  %v = or i64 %acc, %sh
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %out, label %loop
out:
  store i64 %v, ptr @word, align 8
  ret void
}
define i64 @pass_and_return(i64 %x) sanitize_thread {
  call void @ext(i64 %x)
  ret i64 %x
}
define ptr @result() sanitize_thread {
  %r = call ptr @get()
  ret ptr %r
}
define internal void @store_through(ptr %p, ptr %v) sanitize_thread {
  store ptr %v, ptr %p, align 8
  ret void
}
define void @setter(ptr %cfg, ptr %v) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  %mp = load ptr, ptr %f, align 8
  call void @store_through(ptr %mp, ptr %v)
  ret void
}

;--- asm.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define i64 @rd(ptr %p) sanitize_thread {
  %v = call i64 asm "movq ($1), $0", "=r,r"(ptr %p)
  ret i64 %v
}

;--- l3.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define internal void @tsan.phase_latch_if(i1 %c) {
  ret void
}
define i64 @ld(ptr %p) sanitize_thread {
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

;--- l4.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define linkonce_odr void @store_through(ptr %p, ptr %v) sanitize_thread {
  store ptr %v, ptr %p, align 8
  ret void
}
define void @setter(ptr %cfg, ptr %v) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  %mp = load ptr, ptr %f, align 8
  call void @store_through(ptr %mp, ptr %v)
  ret void
}

;--- l5.spec
exclude-writes arr.a.b @8:8

;--- l5.ll
; arr's elements are 24 bytes; the member a.b lies at 8..16 in each. slot holds
; an address 4 bytes into element 1 (at or below the member: refused); slot2
; one 16 bytes into element 1 (above it: accepted).
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.e = type { i64, i64, i64 }
@arr = global [2 x %struct.e] zeroinitializer, align 8
@slot = global ptr getelementptr inbounds (i8, ptr @arr, i64 28), align 8
@slot2 = global ptr getelementptr inbounds (i8, ptr @arr, i64 40), align 8
