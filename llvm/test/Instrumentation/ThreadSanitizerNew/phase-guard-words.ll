; Phase guard, quiet-thread mode (redis-phase-guard.md, section 3). Under
; -tsan-phase-quiet-words the inline hit test builds its access word without
; the fast state's ignore bit (bit 31, a shadow word's is_atomic) and without
; its single bit (bit 30, is_read; also in a module without =fs, which the main
; thread may run while it skips: A45b M2), and the
; module initializes the runtime through __tsan_phase_init, reporting its word
; format (bit 0) and whether it skips on the front test (bit 1). Without the
; flag and without a spec the module is unchanged: no mask, __tsan_init, no
; phase entry at all.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -S | FileCheck %s --check-prefixes=CHECK,PLAIN --implicit-check-not=__tsan_phase_ --implicit-check-not=tsan.fs.word
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -S | FileCheck %s --check-prefixes=CHECK,PLAIN,FS --implicit-check-not=__tsan_phase_ --implicit-check-not=tsan.fs.word
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-phase-quiet-words -S | FileCheck %s --check-prefixes=CHECK,QW
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-quiet-words -S | FileCheck %s --check-prefixes=CHECK,FS,QWFS

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4

; CHECK-LABEL: define i32 @rd(
; CHECK:         %tsan.fs{{[0-9]*}} = load volatile i32
; FS:            %tsan.single{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, 1073741824
; QW:            %tsan.fs.word{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, 1073741823
; QWFS:          %tsan.fs.word{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, 1073741823
; CHECK:         ret i32
define i32 @rd() sanitize_thread {
entry:
  %v = load i32, ptr @g, align 4
  ret i32 %v
}

; CHECK-LABEL: define internal void @tsan.module_ctor(
; PLAIN:         call void @__tsan_init()
; QW:            call void @__tsan_phase_init(i64 0, i32 1)
; QWFS:          call void @__tsan_phase_init(i64 0, i32 3)
