; Phase guard: the compiler findings of audit A53, each with a twin.
; - H1 - a start-up region and a returning handler accept an access only if it
;   stays inside excluded bytes: t_main (found through pthread_create, the
;   automatic start rule) is not attested when its region reads X.arr[i]
;   under "exclude-writes X.a" (a variable index), reads Y whole as one i64
;   under "exclude-writes Y.a" (a partial overlap), or, in a config table's
;   module, writes through its argument; it is attested when it reads X.a
;   exactly, or W[i] with W excluded whole. A handler reading X.arr[sig]
;   refuses; one reading X.a does not.
; - M1 - a weak or common definition does not bound the object: a store past
;   its own size keeps its check (noskip); the same store to a strong
;   definition is skippable.
; - M2 - module-level asm in a config table's module refuses.
; - L1 - a declaring unit passing &X + 1 refuses; passing &X.m does not.
; - L2 - an x86_mmx value in a config table's module refuses.
; - L3 - a member of size 0 refuses.
; - L4 - a program function named tsan.phase_ctor is instrumented (the pass's
;   own constructor is not); an i128 argument, return or insertvalue and an
;   x86_fp80 store refuse; a pointer atomicrmw xchg's stored value is compared.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/h1var.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/x.spec -S 2>&1 | FileCheck %s --check-prefix=H1VAR
; RUN: opt < %t/h1exact.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/x.spec -S 2>&1 | FileCheck %s --check-prefix=H1EXACT
; RUN: opt < %t/h1part.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/y.spec -S 2>&1 | FileCheck %s --check-prefix=H1PART
; RUN: opt < %t/h1whole.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/w.spec -S 2>&1 | FileCheck %s --check-prefix=H1WHOLE
; RUN: opt < %t/h1table.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S 2>&1 | FileCheck %s --check-prefix=H1TABLE
; RUN: opt < %t/hvar.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/xh.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=HVAR
; RUN: opt < %t/hexact.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/xh.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=HEXACT --allow-empty
; RUN: opt < %t/m1.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/m1.spec -S 2>&1 | FileCheck %s --check-prefix=M1 --implicit-check-not='phase guard refused'
; RUN: opt < %t/m2.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=M2
; RUN: opt < %t/l1.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/l1.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=L1
; RUN: opt < %t/l1twin.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/l1.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=L1TWIN --allow-empty
; RUN: opt < %t/mmx.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=MMX
; RUN: opt < %t/l3.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/l3.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=L3
; RUN: opt < %t/ctor.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S 2>&1 | FileCheck %s --check-prefix=CTOR
; RUN: opt < %t/arg128.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ARG128
; RUN: opt < %t/ret128.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=RET128
; RUN: opt < %t/iv128.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=IV128
; RUN: opt < %t/fp80.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=FP80
; RUN: opt < %t/pxchg.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S 2>&1 | FileCheck %s --check-prefix=PXCHG --implicit-check-not='phase guard refused'

; H1VAR-LABEL: define internal void @tsan.phase_ctor(
; H1VAR-NOT:     __tsan_phase_attest
; H1VAR:         ret void
; H1EXACT-LABEL: define internal void @tsan.phase_ctor(
; H1EXACT:       call void @__tsan_phase_attest(i32 1, ptr @t_main,
; H1PART-LABEL: define internal void @tsan.phase_ctor(
; H1PART-NOT:    __tsan_phase_attest
; H1PART:        ret void
; H1WHOLE-LABEL: define internal void @tsan.phase_ctor(
; H1WHOLE:       call void @__tsan_phase_attest(i32 1, ptr @t_main,
; H1TABLE-LABEL: define internal void @tsan.phase_ctor(
; H1TABLE-NOT:   __tsan_phase_attest
; H1TABLE:       ret void

; HVAR: warning: tsan phase guard refused: handler h reads memory the main thread may skip writing
; HEXACT-NOT: phase guard refused

; M1-LABEL: define void @reset_weak(
; M1:         %tsan.fs.noskip{{[0-9]*}} = and i32
; M1:         store i64 0, ptr getelementptr inbounds (i8, ptr @X, i64 16)
; M1-LABEL: define void @reset_common(
; M1:         %tsan.fs.noskip{{[0-9]*}} = and i32
; M1:         store i64 0, ptr getelementptr inbounds (i8, ptr @C, i64 16)
; M1-LABEL: define void @reset_strong(
; M1:         tsan.single{{[0-9]*}} = and i32
; M1:         store i64 0, ptr getelementptr inbounds (i8, ptr @Z, i64 16)

; M2: warning: tsan phase guard refused: config-table static_configs: the module has module-level asm, which the run-time compare cannot see

; L1: warning: tsan phase guard refused: the address of excluded X.p is passed to take
; L1TWIN-NOT: phase guard refused

; MMX: warning: tsan phase guard refused: m: an x86_mmx value in the module of config-table static_configs

; L3: warning: tsan phase guard refused: X.f at @8:0 is empty or ends above 2^62

; CTOR: warning: tsan phase guard refused: the name tsan.phase_ctor is taken by the program
; CTOR-LABEL: define void @tsan.phase_ctor(ptr %p)
; CTOR:         %tsan.fs{{[0-9]*}} = load volatile i32
; CTOR-LABEL: define internal void @tsan.phase_ctor.1()
; CTOR-NOT:     __tsan_func_entry
; CTOR:         ret void

; ARG128: warning: tsan phase guard refused: a: a value wider than 8 bytes stored, passed or returned in the module of config-table static_configs
; RET128: warning: tsan phase guard refused: r: a value wider than 8 bytes stored, passed or returned in the module of config-table static_configs
; IV128: warning: tsan phase guard refused: v: a value wider than 8 bytes stored, passed or returned in the module of config-table static_configs
; FP80: warning: tsan phase guard refused: f: a value wider than 8 bytes stored, passed or returned in the module of config-table static_configs

; PXCHG-LABEL: define void @px(
; PXCHG:         ptrtoint ptr %q to i64
; PXCHG:         call void @tsan.phase_latch_if(
; PXCHG-NEXT:    %old = atomicrmw xchg ptr @pw, ptr %q seq_cst, align 8

;--- x.spec
exclude-writes X.a @0:8

;--- xh.spec
exclude-writes X.a @0:8
handler h

;--- y.spec
exclude-writes Y.a @0:4

;--- w.spec
exclude-all W

;--- cfg.spec
exclude-writes srv.cpulist @8:8
config-table static_configs @16

;--- m1.spec
exclude-all X
exclude-all C
exclude-all Z

;--- l1.spec
exclude-writes X.p @8:8

;--- l3.spec
exclude-writes X.f @8:0

;--- h1var.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.S = type { ptr, [4 x i64] }
@X = global %struct.S zeroinitializer, align 8
@go = internal global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @t_main(ptr %p) sanitize_thread {
  %i = ptrtoint ptr %p to i64
  %e = getelementptr inbounds %struct.S, ptr @X, i64 0, i32 1, i64 %i
  %v = load volatile i64, ptr %e, align 8
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define void @start(ptr %t) sanitize_thread {
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @t_main, ptr inttoptr (i64 1 to ptr))
  ret void
}

;--- h1exact.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.S = type { ptr, [4 x i64] }
@X = global %struct.S zeroinitializer, align 8
@go = internal global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @t_main(ptr %p) sanitize_thread {
  %v = load volatile ptr, ptr @X, align 8
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define void @start(ptr %t) sanitize_thread {
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @t_main, ptr null)
  ret void
}

;--- h1part.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.P = type { i32, i32 }
@Y = global %struct.P zeroinitializer, align 8
@go = internal global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @t_main(ptr %p) sanitize_thread {
  %w = load volatile i64, ptr @Y, align 8
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define void @start(ptr %t) sanitize_thread {
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @t_main, ptr null)
  ret void
}

;--- h1whole.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@W = global [4 x i64] zeroinitializer, align 8
@go = internal global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @t_main(ptr %p) sanitize_thread {
  %i = ptrtoint ptr %p to i64
  %e = getelementptr inbounds [4 x i64], ptr @W, i64 0, i64 %i
  %v = load volatile i64, ptr %e, align 8
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define void @start(ptr %t) sanitize_thread {
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @t_main, ptr inttoptr (i64 1 to ptr))
  ret void
}

;--- h1table.ll
; A config table's module whose start routine writes through its argument.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@go = internal global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @t_main(ptr %arg) sanitize_thread {
  store i64 1, ptr %arg, align 8
  store atomic i32 1, ptr @go release, align 4
  ret ptr null
}
define void @start(ptr %t, ptr %a) sanitize_thread {
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @t_main, ptr %a)
  ret void
}

;--- hvar.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.S = type { ptr, [4 x i64] }
@X = global %struct.S zeroinitializer, align 8
@last = global i64 0, align 8
define void @h(i32 %sig) sanitize_thread {
  %i = sext i32 %sig to i64
  %e = getelementptr inbounds %struct.S, ptr @X, i64 0, i32 1, i64 %i
  %v = load volatile i64, ptr %e, align 8
  ret void
}

;--- hexact.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.S = type { ptr, [4 x i64] }
@X = global %struct.S zeroinitializer, align 8
define void @h(i32 %sig) sanitize_thread {
  %v = load volatile ptr, ptr @X, align 8
  ret void
}

;--- m1.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.F = type { i32, [0 x i64] }
@X = weak global %struct.F zeroinitializer, align 8
@C = common global [1 x i64] zeroinitializer, align 8
@Z = global %struct.F zeroinitializer, align 8
define void @reset_weak() sanitize_thread {
  store i64 0, ptr getelementptr inbounds (i8, ptr @X, i64 16), align 8
  ret void
}
define void @reset_common() sanitize_thread {
  store i64 0, ptr getelementptr inbounds (i8, ptr @C, i64 16), align 8
  ret void
}
define void @reset_strong() sanitize_thread {
  store i64 0, ptr getelementptr inbounds (i8, ptr @Z, i64 16), align 8
  ret void
}

;--- m2.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
module asm ".globl cfg_publish"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8

;--- l1.ll
; A unit that only declares X (24 bytes) hands out &X + 1.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.S3 = type { i64, ptr, i64 }
@X = external global %struct.S3, align 8
declare void @take(ptr)
define void @f() sanitize_thread {
  call void @take(ptr getelementptr inbounds (i8, ptr @X, i64 24))
  ret void
}

;--- l1twin.ll
; The same unit handing out &X.m (offset 16, outside the member and its
; top-level member).
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.S3 = type { i64, ptr, i64 }
@X = external global %struct.S3, align 8
declare void @take(ptr)
define void @f() sanitize_thread {
  call void @take(ptr getelementptr inbounds (i8, ptr @X, i64 16))
  ret void
}

;--- mmx.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
declare void @use_mmx(x86_mmx)
define void @m(i64 %v) sanitize_thread {
  %x = bitcast i64 %v to x86_mmx
  call void @use_mmx(x86_mmx %x)
  ret void
}

;--- l3.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.T = type { i64, ptr }
@X = global %struct.T zeroinitializer, align 8
define void @f() sanitize_thread {
  store ptr null, ptr getelementptr inbounds (i8, ptr @X, i64 8), align 8
  ret void
}

;--- ctor.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define void @tsan.phase_ctor(ptr %p) sanitize_thread {
  %v = load i32, ptr %p, align 4
  ret void
}

;--- arg128.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
declare void @ext128(i128)
define void @a(i64 %v) sanitize_thread {
  %w = zext i64 %v to i128
  call void @ext128(i128 %w)
  ret void
}

;--- ret128.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define i128 @r(i64 %v) sanitize_thread {
  %w = zext i64 %v to i128
  ret i128 %w
}

;--- iv128.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define { i128 } @v(i64 %x) sanitize_thread {
  %w = zext i64 %x to i128
  %a = insertvalue { i128 } poison, i128 %w, 0
  ret { i128 } %a
}

;--- fp80.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@ld = global x86_fp80 0xK00000000000000000000, align 16
define void @f(i64 %v) sanitize_thread {
  %d = bitcast i64 %v to double
  %e = fpext double %d to x86_fp80
  store x86_fp80 %e, ptr @ld, align 16
  ret void
}

;--- pxchg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@pw = global ptr null, align 8
define void @px(ptr %q) sanitize_thread {
  %old = atomicrmw xchg ptr @pw, ptr %q seq_cst, align 8
  ret void
}
