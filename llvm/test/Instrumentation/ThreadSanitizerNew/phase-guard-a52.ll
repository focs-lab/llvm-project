; Phase guard: the compiler findings of audit A52, each with a twin.
; - H1 - a declaration never bounds the object. X is declared with a flexible
;   array member ({ i32, [0 x i64] }, 8 bytes here), Z with an incomplete
;   type: a store beyond X's declared size, and one to Z, keep their checks
;   in front of the skip (noskip); the same store to an unlisted Y stays
;   skippable. A member path on a declared array refuses.
; - M1 - in the table's module, the value an atomicrmw or cmpxchg stores is
;   compared like a store's (a constant one is not, the twin); any inline
;   asm, a naked function, and a non-constant scalar wider than 8 bytes
;   leaving the code refuse (a constant i128 store does not).
; - L1 - a program function holding the name tsan.phase_ctor refuses, and the
;   refusal's latch goes into the pass's own (renamed) constructor.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/h1.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/h1.spec -S 2>&1 | FileCheck %s --check-prefix=H1 --implicit-check-not='phase guard refused'
; RUN: opt < %t/h1a.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/h1a.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=H1A
; RUN: opt < %t/atomics.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S 2>&1 | FileCheck %s --check-prefix=ATOM --implicit-check-not='phase guard refused'
; RUN: opt < %t/asmvoid.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ASMV
; RUN: opt < %t/naked.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=NAKED
; RUN: opt < %t/wide.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=WIDE
; RUN: opt < %t/wide0.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=WIDE0 --allow-empty
; RUN: opt < %t/ctorname.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S 2>&1 | FileCheck %s --check-prefix=CTOR

; H1-LABEL: define void @reset(
; H1:         %tsan.fs.noskip{{[0-9]*}} = and i32
; H1:         store i64 0, ptr getelementptr inbounds (i8, ptr @X, i64 16)
; H1-LABEL: define void @reset_z(
; H1:         %tsan.fs.noskip{{[0-9]*}} = and i32
; H1:         store i32 0, ptr @Z
; H1-LABEL: define void @reset_twin(
; H1:         tsan.single{{[0-9]*}} = and i32
; H1:         store i64 0, ptr getelementptr inbounds (i8, ptr @Y, i64 16)

; H1A: warning: tsan phase guard refused: A is an array this unit does not bound, so its elements' .f cannot be counted here

; ATOM-LABEL: define void @xchg(
; ATOM:         sub i64 %v, ptrtoint (ptr @srv to i64)
; ATOM:         call void @tsan.phase_latch_if(
; ATOM-NEXT:    %old = atomicrmw xchg ptr @w, i64 %v seq_cst, align 8
; ATOM-LABEL: define void @cas(
; ATOM:         sub i64 %v, ptrtoint (ptr @srv to i64)
; ATOM:         call void @tsan.phase_latch_if(
; ATOM-NEXT:    %r = cmpxchg ptr @w, i64 0, i64 %v seq_cst seq_cst, align 8
; ATOM-LABEL: define void @xchg0(
; ATOM-NOT:     call void @tsan.phase_latch_if(
; ATOM:         %old0 = atomicrmw xchg ptr @w, i64 0 seq_cst, align 8

; ASMV: warning: tsan phase guard refused: put: inline asm in the module of config-table static_configs (the run-time compare cannot see it)

; NAKED: warning: tsan phase guard refused: nk: a naked function in the module of config-table static_configs (the run-time compare cannot see it)

; WIDE: warning: tsan phase guard refused: st: a value wider than 8 bytes stored, passed or returned in the module of config-table static_configs (the run-time compare cannot see it)
; WIDE0-NOT: phase guard refused

; CTOR: warning: tsan phase guard refused: the name tsan.phase_ctor is taken by the program
; CTOR-LABEL: define internal void @tsan.phase_ctor.1()
; CTOR:         call void @__tsan_phase_latch_off()

;--- h1.spec
exclude-all X
exclude-all Z

;--- h1.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.S = type { i32, [0 x i64] }
%struct.T = type opaque
@X = external global %struct.S, align 8
@Y = external global %struct.S, align 8
@Z = external global %struct.T, align 8
define void @reset() sanitize_thread {
  store i64 0, ptr getelementptr inbounds (i8, ptr @X, i64 16), align 8
  ret void
}
define void @reset_z() sanitize_thread {
  store i32 0, ptr @Z, align 4
  ret void
}
define void @reset_twin() sanitize_thread {
  store i64 0, ptr getelementptr inbounds (i8, ptr @Y, i64 16), align 8
  ret void
}

;--- h1a.spec
exclude-writes A.f @8:8

;--- h1a.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.s = type { i64, i64 }
@A = external global [4 x %struct.s], align 8
define void @f() sanitize_thread {
  store i64 0, ptr getelementptr inbounds (i8, ptr @A, i64 8), align 8
  ret void
}

;--- cfg.spec
exclude-writes srv.cpulist @8:8
config-table static_configs @16

;--- atomics.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@w = global i64 0, align 8
define void @xchg(i64 %a, i64 %b) sanitize_thread {
  %v = or i64 %a, %b
  %old = atomicrmw xchg ptr @w, i64 %v seq_cst, align 8
  ret void
}
define void @cas(i64 %a, i64 %b) sanitize_thread {
  %v = or i64 %a, %b
  %r = cmpxchg ptr @w, i64 0, i64 %v seq_cst seq_cst, align 8
  ret void
}
define void @xchg0() sanitize_thread {
  %old0 = atomicrmw xchg ptr @w, i64 0 seq_cst, align 8
  ret void
}

;--- asmvoid.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@w = global i64 0, align 8
define void @put(i64 %v) sanitize_thread {
  call void asm sideeffect "movq $1, $0", "=*m,r"(ptr elementtype(i64) @w, i64 %v)
  ret void
}

;--- naked.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define void @nk() naked {
  call void asm sideeffect "ret", ""()
  unreachable
}

;--- wide.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@wide = global i128 0, align 16
define void @st(i64 %v) sanitize_thread {
  %w = zext i64 %v to i128
  store i128 %w, ptr @wide, align 16
  ret void
}

;--- wide0.ll
; wide.ll with a constant stored.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@wide = global i128 0, align 16
define void @st() sanitize_thread {
  store i128 0, ptr @wide, align 16
  ret void
}

;--- ctorname.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define void @tsan.phase_ctor() sanitize_thread {
  ret void
}
