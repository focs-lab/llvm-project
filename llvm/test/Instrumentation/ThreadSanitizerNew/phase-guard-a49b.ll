; Phase guard, R11 in the config table's own module by value (audit A49b H1,
; H2, M1, M2). In a module that defines or declares a config table, every
; 8-byte value it loads or rebuilds is compared at run time with the
; addresses that may reach an excluded member: the holder's own address
; (srv) and the top-level member holding it (srv.cpulist, 8 bytes at 8). A
; match calls __tsan_phase_latch_off. The field loads the static check
; judged are not compared; everything else is, whatever its route.
; - ROUTE1 - an in-entry offset read at run time (offsetof idiom) reaches the
;   field: not judged statically, so the loaded pointer is compared and its
;   store is not refused. The remark counts the module's compares.
; - ROUTE5 - a select of constant offsets, as SimplifyCFG makes: compared.
; - TWIN - the accepted module of phase-guard-config-table.ll; its judged
;   field load gets no compare, the load through the member pointer does.
; - INTS - an i64 load, an inttoptr and a cmpxchg result are compared; an i32
;   load (a piece of a pointer) is not.
; - NOTABLE - the same load in a module without a config table (accepted):
;   no compare.
; - VEC, WIDE, AGG, LOADREL - a vector value, an i128 or aggregate load, and a
;   relative load (an intrinsic reading a pointer) in the table's module are
;   refused. They read another global, which the static check never takes for
;   an entry, so only these rules see them.
; - PIECES - an i64 put together from two shifted i32 pieces and stored is
;   refused (an address above 4 GiB needs two pieces); SUMS, a difference of
;   two extended ints and one shifted piece, is accepted.
; - The constructor turns the guard off when an excluded holder lies below
;   4 GiB, where one 32-bit piece could hold an address (ROUTE1). The branch
;   and the latch call sit in an internal helper, so no function the pass
;   instruments gains a block: the module analyses the function pass reuses
;   do not know new blocks.
; - STARTREG - a start routine in the table's module whose start-up region
;   has a compared load is still attested: the region checks pass over the
;   helper call (it touches nothing and at most turns the guard off).
; - WEAK - a member pointer passed to a weak function of the module is
;   refused (its linked body may be another unit's); the internal callee of
;   TWIN is accepted.
; - PACKEDCOUNT, PACKEDSTRIDE - a packed table whose debug info disagrees with
;   its size is refused (count x stride != allocation).

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/route1.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ROUTE1D
; RUN: opt < %t/route1.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o - 2>&1 | FileCheck %s --check-prefix=ROUTE1
; RUN: opt < %t/route5.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o - 2>&1 | FileCheck %s --check-prefix=ROUTE5
; RUN: opt < %t/twin.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o - 2>&1 | FileCheck %s --check-prefix=TWIN
; RUN: opt < %t/twin.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=TWIND --allow-empty
; RUN: opt < %t/ints.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o - 2>&1 | FileCheck %s --check-prefix=INTS
; RUN: opt < %t/notable.ll -passes=tsan-module -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/nocfg.spec -S -o - 2>&1 | FileCheck %s --check-prefix=NOTABLE
; RUN: opt < %t/vec.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=VEC
; RUN: opt < %t/wide.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=WIDE
; RUN: opt < %t/agg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=AGG
; RUN: opt < %t/loadrel.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=LOADREL
; RUN: opt < %t/weak.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=WEAK
; RUN: opt < %t/pieces.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PIECES
; RUN: opt < %t/sums.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=SUMS --allow-empty
; RUN: opt < %t/startreg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o - 2>&1 | FileCheck %s --check-prefix=STARTREG
; RUN: opt < %t/packed-count.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/packed.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PACKEDCOUNT
; RUN: opt < %t/packed-stride.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/packed.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PACKEDSTRIDE

; ROUTE1D-NOT: phase guard refused
; ROUTE1D: remark: tsan phase guard: config-table static_configs: 2 loaded or rebuilt values compared with the excluded addresses at run time
; ROUTE1D-NOT: phase guard refused

; ROUTE1-LABEL: define void @remember(
; ROUTE1:         %mp = load ptr, ptr %slot, align 8
; ROUTE1-NEXT:    [[I:%.*]] = ptrtoint ptr %mp to i64
; ROUTE1-NEXT:    [[O:%.*]] = sub i64 [[I]], ptrtoint (ptr @srv to i64)
; ROUTE1-NEXT:    {{%.*}} = icmp ult i64 [[O]], 4611686018427387904
; ROUTE1-NEXT:    {{%.*}} = icmp eq i64 [[O]], 0
; ROUTE1-NEXT:    [[M:%.*]] = sub i64 [[O]], 8
; ROUTE1-NEXT:    {{%.*}} = icmp ult i64 [[M]], 8
; ROUTE1:         call void @tsan.phase_latch_if(i1 {{%.*}})
; ROUTE1:         ptrtoint ptr %mp to i64
; ROUTE1:         call void @tsan.phase_latch_if(i1 {{%.*}})
; ROUTE1-NEXT:    store ptr %mp, ptr @leaked, align 8
; ROUTE1-LABEL: define internal void @tsan.phase_ctor(
; ROUTE1-NEXT:    call void @tsan.phase_latch_if(i1 icmp ult (i64 ptrtoint (ptr @srv to i64), i64 4294967296))
; ROUTE1-LABEL: define internal void @tsan.phase_latch_if(i1 %0)
; ROUTE1-NEXT:    br i1 %0, label %off, label %done, !prof
; ROUTE1:       off:
; ROUTE1-NEXT:    call void @__tsan_phase_latch_off()
; ROUTE1-NEXT:    br label %done
; ROUTE1:       done:
; ROUTE1-NEXT:    ret void

; ROUTE5-LABEL: define ptr @pick(
; ROUTE5:         %mp = load ptr, ptr %slot, align 8
; ROUTE5-NEXT:    ptrtoint ptr %mp to i64

; TWIN-LABEL: define void @setter(
; TWIN:           %mp = load ptr, ptr %f, align 8
; TWIN-NEXT:      %old = load ptr, ptr %mp, align 8
; TWIN-NEXT:      ptrtoint ptr %old to i64
; TWIN-LABEL: define ptr @copy_entry(
; TWIN:           %mp = load ptr, ptr %f, align 8
; TWIN-NEXT:      %s = load ptr, ptr %mp, align 8
; TWIN-NEXT:      ptrtoint ptr %s to i64
; TWIND-NOT: phase guard refused

; INTS-LABEL: define i64 @ld64(
; INTS:           %v = load i64, ptr %p, align 8
; INTS-NEXT:      sub i64 %v, ptrtoint (ptr @srv to i64)
; INTS-LABEL: define i32 @ld32(
; INTS:           %w = load i32, ptr %p, align 4
; INTS-NEXT:      ret i32 %w
; INTS-LABEL: define ptr @rebuild(
; INTS:           %q = inttoptr i64 %x to ptr
; INTS-NEXT:      ptrtoint ptr %q to i64
; INTS-LABEL: define ptr @swap(
; INTS:           %r = cmpxchg ptr %p, ptr %o, ptr %n seq_cst seq_cst, align 8
; INTS-NEXT:      extractvalue { ptr, i1 } %r, 0

; NOTABLE-NOT:    phase guard refused
; NOTABLE-LABEL: define i64 @ld64(
; NOTABLE:        %v = load i64, ptr %p, align 8
; NOTABLE-NEXT:   ret i64 %v

; VEC: warning: tsan phase guard refused: vec: a vector value in the module of config-table static_configs may carry a member pointer in pieces
; WIDE: warning: tsan phase guard refused: wide: a wide load in the module of config-table static_configs (the run-time compare cannot see it)
; AGG: warning: tsan phase guard refused: agg: an aggregate load in the module of config-table static_configs (the run-time compare cannot see it)
; LOADREL: warning: tsan phase guard refused: rel: an intrinsic that reads memory into a value in the module of config-table static_configs (the run-time compare cannot see it)
; PIECES: warning: tsan phase guard refused: join: a pointer-sized integer is assembled from narrower pieces in the module of config-table static_configs
; SUMS-NOT: phase guard refused
; WEAK: warning: tsan phase guard refused: setter: the member-pointer field of static_configs holds a member pointer that is passed to a replaceable definition, store_through
; STARTREG-NOT: phase guard refused
; STARTREG-LABEL: define internal ptr @worker(
; STARTREG:         call void @tsan.phase_latch_if(
; STARTREG:         call void @__tsan_phase_startup_end()
; STARTREG-NEXT:    call void @__tsan_atomic32_store(ptr @flag, i32 1, i32 3)
; STARTREG-LABEL: define internal void @tsan.phase_ctor(
; STARTREG:         call void @__tsan_phase_attest(i32 1, ptr @worker,
; PACKEDCOUNT: warning: tsan phase guard refused: config-table static_configs: static_configs's debug info disagrees with its size
; PACKEDSTRIDE: warning: tsan phase guard refused: config-table static_configs: static_configs's debug info disagrees with its size

;--- cfg.spec
exclude-writes srv.cpulist @8:8
config-table static_configs @16

;--- nocfg.spec
exclude-writes srv.cpulist @8:8

;--- packed.spec
exclude-writes srv.cpulist @8:8
config-table static_configs config

;--- route1.ll
; config.c's remember(k): the field's offset is a global read at run time.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@cfg_field_off = global i64 16, align 8
@leaked = global ptr null, align 8
define void @remember(i64 %k) sanitize_thread {
  %off = load i64, ptr @cfg_field_off, align 8
  %e = getelementptr inbounds [2 x %struct.entry], ptr @static_configs, i64 0, i64 %k
  %slot = getelementptr inbounds i8, ptr %e, i64 %off
  %mp = load ptr, ptr %slot, align 8
  store ptr %mp, ptr @leaked, align 8
  ret void
}

;--- route5.ll
; Two field reads of one entry sunk into one load of a selected offset.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define ptr @pick(ptr %e, i1 %f) sanitize_thread {
  %o = select i1 %f, i64 16, i64 0
  %slot = getelementptr inbounds i8, ptr %e, i64 %o
  %mp = load ptr, ptr %slot, align 8
  ret ptr %mp
}

;--- twin.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
declare ptr @sdsnew(ptr) nounwind
declare ptr @malloc(i64) nounwind
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
define internal void @store_through(ptr %p, ptr %v) sanitize_thread {
  store ptr %v, ptr %p, align 8
  ret void
}
define void @setter(ptr %cfg, ptr %v) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  %mp = load ptr, ptr %f, align 8
  %old = load ptr, ptr %mp, align 8
  %isnull = icmp eq ptr %old, null
  call void @store_through(ptr %mp, ptr %v)
  ret void
}
define ptr @copy_entry() sanitize_thread {
  %new = call ptr @malloc(i64 24)
  call void @llvm.memcpy.p0.p0.i64(ptr %new, ptr @static_configs, i64 24, i1 false)
  %f = getelementptr inbounds i8, ptr %new, i64 16
  %mp = load ptr, ptr %f, align 8
  %s = load ptr, ptr %mp, align 8
  ret ptr %new
}

;--- weak.ll
; twin.ll with store_through weak: another unit's strong definition is the
; one linked.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define weak void @store_through(ptr %p, ptr %v) sanitize_thread {
  store ptr %v, ptr %p, align 8
  ret void
}
define void @setter(ptr %cfg, ptr %v) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  %mp = load ptr, ptr %f, align 8
  call void @store_through(ptr %mp, ptr %v)
  ret void
}

;--- ints.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define i64 @ld64(ptr %p) sanitize_thread {
  %v = load i64, ptr %p, align 8
  ret i64 %v
}
define i32 @ld32(ptr %p) sanitize_thread {
  %w = load i32, ptr %p, align 4
  ret i32 %w
}
define ptr @rebuild(i64 %x) sanitize_thread {
  %q = inttoptr i64 %x to ptr
  ret ptr %q
}
define ptr @swap(ptr %p, ptr %o, ptr %n) sanitize_thread {
  %r = cmpxchg ptr %p, ptr %o, ptr %n seq_cst seq_cst, align 8
  %v = extractvalue { ptr, i1 } %r, 0
  ret ptr %v
}

;--- notable.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
define i64 @ld64(ptr %p) sanitize_thread {
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

;--- vec.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@buf = global [4 x ptr] zeroinitializer, align 16
define <2 x ptr> @vec() sanitize_thread {
  %v = load <2 x ptr>, ptr @buf, align 16
  ret <2 x ptr> %v
}

;--- wide.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@buf = global [4 x ptr] zeroinitializer, align 16
define i128 @wide() sanitize_thread {
  %v = load i128, ptr @buf, align 16
  ret i128 %v
}

;--- agg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@buf = global [4 x ptr] zeroinitializer, align 16
define { ptr, i64 } @agg() sanitize_thread {
  %v = load { ptr, i64 }, ptr @buf, align 8
  ret { ptr, i64 } %v
}

;--- loadrel.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
declare ptr @llvm.load.relative.i64(ptr, i64)
define ptr @rel(ptr %p) sanitize_thread {
  %v = call ptr @llvm.load.relative.i64(ptr %p, i64 0)
  ret ptr %v
}

;--- pieces.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@out = global i64 0, align 8
define void @join(i32 %hi, i32 %lo) sanitize_thread {
  %h = zext i32 %hi to i64
  %s = shl i64 %h, 32
  %l = zext i32 %lo to i64
  %v = or i64 %s, %l
  store i64 %v, ptr @out, align 8
  ret void
}

;--- sums.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@out = global i64 0, align 8
define void @sums(i32 %a, i32 %b) sanitize_thread {
  %x = sext i32 %a to i64
  %y = sext i32 %b to i64
  %d = sub i64 %x, %y
  store i64 %d, ptr @out, align 8
  %s = shl i64 %x, 3
  store i64 %s, ptr @out, align 8
  ret void
}

;--- startreg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [2 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr null }, %struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@flag = global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @worker(ptr %a) sanitize_thread {
  %x = alloca i64, align 8
  store i64 5, ptr %x, align 8
  %v = load i64, ptr %x, align 8
  store atomic i32 1, ptr @flag release, align 4
  ret ptr null
}
define void @start(ptr %t, ptr %arg) sanitize_thread {
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr %arg)
  ret void
}

;--- packed-count.ll
; packed-ok.ll with a third entry its debug info does not count: the DWARF table
; is 48 bytes, the global 72.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global <{ { ptr, i64, ptr }, { ptr, i64, ptr }, { ptr, i64, ptr } }> <{ { ptr, i64, ptr } { ptr null, i64 0, ptr null }, { ptr, i64, ptr } { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }, { ptr, i64, ptr } { ptr null, i64 0, ptr null } }>, align 8, !dbg !0
define ptr @peek(i64 %i) sanitize_thread {
  %e = getelementptr inbounds { ptr, i64, ptr }, ptr @static_configs, i64 %i
  %f = getelementptr inbounds i8, ptr %e, i64 16
  %mp = load ptr, ptr %f, align 8
  %s = load ptr, ptr %mp, align 8
  ret ptr %s
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!10, !11}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "static_configs", scope: !2, file: !3, line: 1, type: !4, isLocal: false, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "t", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !12)
!3 = !DIFile(filename: "t.c", directory: "/")
!4 = !DICompositeType(tag: DW_TAG_array_type, baseType: !5, size: 384, elements: !13)
!5 = !DICompositeType(tag: DW_TAG_structure_type, name: "entry", file: !3, line: 1, size: 192, elements: !6)
!6 = !{!7, !8, !9}
!7 = !DIDerivedType(tag: DW_TAG_member, name: "name", scope: !5, file: !3, line: 1, baseType: !14, size: 64)
!8 = !DIDerivedType(tag: DW_TAG_member, name: "flags", scope: !5, file: !3, line: 1, baseType: !15, size: 64, offset: 64)
!9 = !DIDerivedType(tag: DW_TAG_member, name: "config", scope: !5, file: !3, line: 1, baseType: !14, size: 64, offset: 128)
!10 = !{i32 7, !"Dwarf Version", i32 5}
!11 = !{i32 2, !"Debug Info Version", i32 3}
!12 = !{!0}
!13 = !{!16}
!14 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!15 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!16 = !DISubrange(count: 2)


;--- packed-stride.ll
; packed-ok.ll with an entry size that does not divide the global: the DWARF
; entry is 20 bytes, the table has no size of its own, the global is 48.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global <{ { ptr, i64, ptr }, { ptr, i64, ptr } }> <{ { ptr, i64, ptr } { ptr null, i64 0, ptr null }, { ptr, i64, ptr } { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) } }>, align 8, !dbg !0
define ptr @peek(i64 %i) sanitize_thread {
  %e = getelementptr inbounds { ptr, i64, ptr }, ptr @static_configs, i64 %i
  %f = getelementptr inbounds i8, ptr %e, i64 16
  %mp = load ptr, ptr %f, align 8
  %s = load ptr, ptr %mp, align 8
  ret ptr %s
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!10, !11}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "static_configs", scope: !2, file: !3, line: 1, type: !4, isLocal: false, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "t", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !12)
!3 = !DIFile(filename: "t.c", directory: "/")
!4 = !DICompositeType(tag: DW_TAG_array_type, baseType: !5, elements: !13)
!5 = !DICompositeType(tag: DW_TAG_structure_type, name: "entry", file: !3, line: 1, size: 160, elements: !6)
!6 = !{!7, !8, !9}
!7 = !DIDerivedType(tag: DW_TAG_member, name: "name", scope: !5, file: !3, line: 1, baseType: !14, size: 64)
!8 = !DIDerivedType(tag: DW_TAG_member, name: "flags", scope: !5, file: !3, line: 1, baseType: !15, size: 64, offset: 64)
!9 = !DIDerivedType(tag: DW_TAG_member, name: "config", scope: !5, file: !3, line: 1, baseType: !14, size: 64, offset: 128)
!10 = !{i32 7, !"Dwarf Version", i32 5}
!11 = !{i32 2, !"Debug Info Version", i32 3}
!12 = !{!0}
!13 = !{!16}
!14 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!15 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!16 = !DISubrange(count: 2)

