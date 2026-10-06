; Callees are nounwind, as clang emits them for C: post-dominance refuses a
; plain call that may unwind.
; -tsan-sfi-judge-calls: the sync-free summary of a callee judges its calls to
; functions without a body as the scan between two accesses does -- by the
; library table, the intrinsic properties and the nosync attribute -- and its
; loop part takes a call as returning when it or its callee is willreturn.
; Without the flag every declaration reads as synchronizing and looping, so a
; callee that copies with memcpy or measures with strlen blocks both
; directions.
;
; Each caller stores to @x, calls, and stores to @x again. Dominance removes
; the second store, post-dominance the first; a callee that may synchronize
; keeps both, and one that may not return keeps the first under
; post-dominance.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefixes=DOM,DOM-OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-sfi-judge-calls -S | FileCheck %s --check-prefixes=DOM,DOM-ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -S | FileCheck %s --check-prefixes=PD,PD-OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -tsan-sfi-judge-calls -S | FileCheck %s --check-prefixes=PD,PD-ON

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@m = global i64 0, align 8

declare void @llvm.memcpy.p0.p0.i64(ptr noalias nocapture writeonly, ptr noalias nocapture readonly, i64, i1 immarg)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture)
declare i64 @strlen(ptr nocapture) nounwind willreturn memory(argmem: read)
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare void @unknown() nounwind
declare void @nosync_may_block() nosync nounwind

define internal void @copies(ptr %d, ptr %s, i64 %n) nounwind {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 %n, i1 false)
  ret void
}

define internal i64 @measures(ptr %s) nounwind {
  %buf = alloca [16 x i8], align 1
  call void @llvm.lifetime.start.p0(i64 16, ptr %buf)
  %n = call i64 @strlen(ptr %s)
  call void @llvm.lifetime.end.p0(i64 16, ptr %buf)
  ret i64 %n
}

define internal void @copies_and_unlocks(ptr %d, ptr %s, i64 %n) nounwind {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 %n, i1 false)
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret void
}

define internal void @copies_and_calls_unknown(ptr %d, ptr %s, i64 %n) nounwind {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 %n, i1 false)
  call void @unknown()
  ret void
}

define internal void @copies_and_may_block(ptr %d, ptr %s, i64 %n) nounwind {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 %n, i1 false)
  call void @nosync_may_block()
  ret void
}

; Positive: memcpy.
; DOM-LABEL:   @across_memcpy(
; DOM-OFF:           call void @__tsan_write4(ptr @x)
; DOM-ON:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-OFF:       call void @__tsan_write4(ptr @x)
; DOM-ON-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; DOM:           store i32 2, ptr @x
; PD-LABEL:    @across_memcpy(
; PD-OFF:        call void @__tsan_write4(ptr @x)
; PD-ON-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
; PD:            store i32 1, ptr @x
; PD-OFF:            call void @__tsan_write4(ptr @x)
; PD-ON:            call void @__tsan_write4_keep(ptr @x)
; PD-NEXT:       store i32 2, ptr @x
define void @across_memcpy(ptr %d, ptr %s, i64 %n) nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @copies(ptr %d, ptr %s, i64 %n)
  store i32 2, ptr @x, align 4
  ret void
}

; Positive: strlen and lifetime markers.
; DOM-LABEL:   @across_strlen(
; DOM-OFF:           call void @__tsan_write4(ptr @x)
; DOM-ON:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-OFF:       call void @__tsan_write4(ptr @x)
; DOM-ON-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; DOM:           store i32 2, ptr @x
; PD-LABEL:    @across_strlen(
; PD-OFF:        call void @__tsan_write4(ptr @x)
; PD-ON-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
; PD:            store i32 1, ptr @x
; PD-OFF:            call void @__tsan_write4(ptr @x)
; PD-ON:            call void @__tsan_write4_keep(ptr @x)
; PD-NEXT:       store i32 2, ptr @x
define void @across_strlen(ptr %s) nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  %n = call i64 @measures(ptr %s)
  store i32 2, ptr @x, align 4
  ret void
}

; Negative: the callee also unlocks.
; DOM-LABEL:   @across_unlock(
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
; PD-LABEL:    @across_unlock(
; PD:           call void @__tsan_write4(ptr @x)
; PD-NEXT:      store i32 1, ptr @x
; PD:           call void @__tsan_write4(ptr @x)
; PD-NEXT:      store i32 2, ptr @x
define void @across_unlock(ptr %d, ptr %s, i64 %n) nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @copies_and_unlocks(ptr %d, ptr %s, i64 %n)
  store i32 2, ptr @x, align 4
  ret void
}

; Negative: the callee also calls a declaration nothing is known about.
; DOM-LABEL:   @across_unknown(
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
; PD-LABEL:    @across_unknown(
; PD:           call void @__tsan_write4(ptr @x)
; PD-NEXT:      store i32 1, ptr @x
; PD:           call void @__tsan_write4(ptr @x)
; PD-NEXT:      store i32 2, ptr @x
define void @across_unknown(ptr %d, ptr %s, i64 %n) nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @copies_and_calls_unknown(ptr %d, ptr %s, i64 %n)
  store i32 2, ptr @x, align 4
  ret void
}

; The callee also calls a nosync declaration that is not willreturn: it
; synchronizes with nothing, so dominance crosses it with the flag, but it
; may not return, so post-dominance keeps the first store either way.
; DOM-LABEL:   @across_may_block(
; DOM-OFF:           call void @__tsan_write4(ptr @x)
; DOM-ON:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-OFF:       call void @__tsan_write4(ptr @x)
; DOM-ON-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; DOM:           store i32 2, ptr @x
; PD-LABEL:    @across_may_block(
; PD:           call void @__tsan_write4(ptr @x)
; PD-NEXT:      store i32 1, ptr @x
; PD:           call void @__tsan_write4(ptr @x)
; PD-NEXT:      store i32 2, ptr @x
define void @across_may_block(ptr %d, ptr %s, i64 %n) nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @copies_and_may_block(ptr %d, ptr %s, i64 %n)
  store i32 2, ptr @x, align 4
  ret void
}
