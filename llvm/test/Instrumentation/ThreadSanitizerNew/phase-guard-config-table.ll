; Phase guard, the config table's own module (audit A45b R11). The table's
; entries hold member pointers (Redis: standardConfig.data's first word holds
; &server.X); the spec names that field (a member path, or @OFFSET). In the
; module that defines the table, every pointer loaded from the field, at its
; offset from any base that is not another global (a heap copy of an entry
; counts), must stay an address there: loaded from, stored through, compared,
; or passed to a function of the module whose parameter obeys the same. A
; pointer to the field itself may only be loaded from or stored through. The
; accepted module does all of that (Redis's setters and getters, a heap copy);
; each refused one differs from it in one use.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/good.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=GOOD --allow-empty
; RUN: opt < %t/passed.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PASSED
; RUN: opt < %t/stored.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=STORED
; RUN: opt < %t/callee.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=CALLEE
; RUN: opt < %t/field-addr.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=FIELDADDR
; RUN: opt < %t/good.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/nofield.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=NOFIELD

; GOOD-NOT: phase guard refused
; PASSED: warning: tsan phase guard refused: getter: the member-pointer field of static_configs holds a member pointer that is passed to sdsnew
; STORED: warning: tsan phase guard refused: keep: the member-pointer field of static_configs holds a member pointer that is stored to memory
; CALLEE: warning: tsan phase guard refused: setter: the member-pointer field of static_configs holds a member pointer that is passed to sdsnew
; FIELDADDR: warning: tsan phase guard refused: lend: the member-pointer field of static_configs has its address used other than to load or store
; NOFIELD: warning: tsan phase guard refused: config-table static_configs names no member-pointer field

;--- cfg.spec
exclude-writes srv.cpulist @8:8
config-table static_configs @16

;--- nofield.spec
exclude-writes srv.cpulist @8:8
config-table static_configs

;--- good.ll
; entry = { ptr name, i64 flags, ptr config }: config (offset 16) holds
; &srv.cpulist. set stores through it, get loads through it and hands the
; string on, a heap copy of an entry is read the same way, and a helper of
; the module receives the member pointer and only stores through it.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@.name = private constant [8 x i8] c"cpulist\00"
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr @.name, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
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
define ptr @getter(ptr %cfg) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  %mp = load ptr, ptr %f, align 8
  %s = load ptr, ptr %mp, align 8
  %r = call ptr @sdsnew(ptr %s)
  ret ptr %r
}
define ptr @copy_entry() sanitize_thread {
  %new = call ptr @malloc(i64 24)
  call void @llvm.memcpy.p0.p0.i64(ptr %new, ptr @static_configs, i64 24, i1 false)
  %f = getelementptr inbounds i8, ptr %new, i64 16
  %mp = load ptr, ptr %f, align 8
  %s = load ptr, ptr %mp, align 8
  ret ptr %new
}

;--- passed.ll
; getter hands the member pointer itself, not the string, to sdsnew.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
declare ptr @sdsnew(ptr) nounwind
define ptr @getter(ptr %cfg) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  %mp = load ptr, ptr %f, align 8
  %r = call ptr @sdsnew(ptr %mp)
  ret ptr %r
}

;--- stored.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@kept = global ptr null, align 8
define void @keep(ptr %cfg) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  %mp = load ptr, ptr %f, align 8
  store ptr %mp, ptr @kept, align 8
  ret void
}

;--- callee.ll
; The module's helper receives the member pointer and hands it on.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
declare ptr @sdsnew(ptr) nounwind
define internal ptr @wrap(ptr %p) sanitize_thread {
  %r = call ptr @sdsnew(ptr %p)
  ret ptr %r
}
define void @setter(ptr %cfg) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  %mp = load ptr, ptr %f, align 8
  %r = call ptr @wrap(ptr %mp)
  ret void
}

;--- field-addr.ll
; The address of the field itself goes to another function.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
declare void @take(ptr) nounwind
define void @lend(ptr %cfg) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %cfg, i64 16
  call void @take(ptr %f)
  ret void
}
