; Phase guard, the whole-program admission record (redis-phase-guard.md, 3b):
; tsan-phase-summary on the linked program writes phase_summary.txt, the
; extern globals whose address every unit hands only to atomic operations,
; the pthread calls of one kind, and plain loads and stores. A unit compiled
; with the record keeps its plain accesses to a listed global checked, whether
; it defines or only declares it, and only the defining unit registers it.
; Without the record no extern global is exempt (fail closed): the plain store
; gets the front test and nothing is registered.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 %t/linked.ll
; RUN: FileCheck %s --check-prefix=SUM --input-file=%t/sum/phase_summary.txt
; RUN: opt < %t/declarer.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>&1 | FileCheck %s --check-prefix=DECL --implicit-check-not='phase guard refused' --implicit-check-not='call void @__tsan_phase_register'
; RUN: opt < %t/declarer.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -S 2>&1 | FileCheck %s --check-prefix=NOREC --implicit-check-not='call void @__tsan_phase_register'
; RUN: opt < %t/definer.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>&1 | FileCheck %s --check-prefix=DEF
; RUN: opt < %t/definer.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/empty.spec -S 2>&1 | FileCheck %s --check-prefix=NODEF --implicit-check-not='call void @__tsan_phase_register'

; The record lists the admissible extern globals in name order; the global
; stored to memory and the one passed to another function are not in it.
; SUM:      # tsan-summary-id: t1
; SUM:      mtx 2
; SUM-NEXT: ok_atomic 1
; SUM-NEXT: ok_plain 1
; SUM-NOT:  esc
; SUM-NOT:  passed

; DECL-LABEL: define void @main_side(
; DECL-NOT:     tsan.single
; DECL:         %tsan.fs.noskip{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, -1073741825
; DECL-NOT:     tsan.single
; DECL:         store i64 1, ptr @ok_plain
; DECL:         tsan.single{{[0-9]*}} = and i32
; DECL:         store i64 1, ptr @passed
; NOREC-LABEL: define void @main_side(
; NOREC:         tsan.single{{[0-9]*}} = and i32
; NOREC:         store i64 1, ptr @ok_plain

; The definer registers the listed globals it defines, in the record's order.
; DEF-LABEL: define internal void @tsan.phase_ctor(
; DEF:         call void @__tsan_phase_register(ptr @mtx, i64 1, i64 40, i64 40, i32 2)
; DEF-NEXT:    call void @__tsan_phase_register(ptr @ok_atomic, i64 1, i64 8, i64 8, i32 1)
; DEF-NEXT:    ret void
; NODEF-LABEL: define internal void @tsan.phase_ctor(
; NODEF-NEXT:    ret void

;--- ext.txt
# tsan-external-symbols v1

;--- empty.spec
# AUTO: an empty phase-guard spec

;--- linked.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@ok_atomic = global i64 0, align 8
@ok_plain = global i64 0, align 8
@mtx = global [40 x i8] zeroinitializer, align 16
@esc = global i64 0, align 8
@passed = global i64 0, align 8
@slot = global ptr null, align 8
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare void @take(ptr)
define i64 @worker() {
  %a = load atomic i64, ptr @ok_atomic acquire, align 8
  %b = load atomic i64, ptr @ok_plain acquire, align 8
  %r0 = call i32 @pthread_mutex_lock(ptr @mtx)
  %r1 = call i32 @pthread_mutex_unlock(ptr @mtx)
  %c = load atomic i64, ptr @esc acquire, align 8
  %d = load atomic i64, ptr @passed acquire, align 8
  %s = add i64 %a, %b
  ret i64 %s
}
; What another unit did, linked in: a plain store to ok_plain (kept checked
; there), esc's address stored to memory, passed's handed to take.
define void @main_side() {
  store i64 1, ptr @ok_plain, align 8
  store ptr @esc, ptr @slot, align 8
  call void @take(ptr @passed)
  ret void
}

;--- declarer.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@ok_plain = external global i64, align 8
@passed = external global i64, align 8
define void @main_side() sanitize_thread {
  store i64 1, ptr @ok_plain, align 8
  store i64 1, ptr @passed, align 8
  ret void
}

;--- definer.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@ok_atomic = global i64 0, align 8
@mtx = global [40 x i8] zeroinitializer, align 16
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
define i64 @worker() sanitize_thread {
  %a = load atomic i64, ptr @ok_atomic acquire, align 8
  %r0 = call i32 @pthread_mutex_lock(ptr @mtx)
  %r1 = call i32 @pthread_mutex_unlock(ptr @mtx)
  ret i64 %a
}
