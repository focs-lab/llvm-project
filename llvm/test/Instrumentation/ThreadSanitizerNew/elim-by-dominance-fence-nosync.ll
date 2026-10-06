; -tsan-de-fence-nosync: a fence does not synchronize under TSan -- the
; runtime issues a hardware fence and does nothing else -- so it does not
; block dominance-based elimination. Every other atomic still does, and the
; C allocation functions still do: the interceptors run the program's
; allocator hooks, which may synchronize.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefixes=DOM,DOM-OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-fence-nosync -S | FileCheck %s --check-prefixes=DOM,DOM-ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -S | FileCheck %s --check-prefixes=PD,PD-OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -tsan-de-fence-nosync -S | FileCheck %s --check-prefixes=PD,PD-ON

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@flag = global i32 0, align 4

declare noalias ptr @malloc(i64) willreturn
declare void @free(ptr) willreturn

; DOM-LABEL:   @across_fence(
; DOM-OFF:           call void @__tsan_write4(ptr @x)
; DOM-ON:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-OFF:       call void @__tsan_write4(ptr @x)
; DOM-ON-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; DOM:           store i32 2, ptr @x
; PD-LABEL:    @across_fence(
; PD-OFF:        call void @__tsan_write4(ptr @x)
; PD-OFF-NEXT:   store i32 1, ptr @x
; PD-ON-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
; PD-ON:         store i32 1, ptr @x
; PD-OFF:            call void @__tsan_write4(ptr @x)
; PD-ON:            call void @__tsan_write4_keep(ptr @x)
; PD-NEXT:       store i32 2, ptr @x
define void @across_fence() sanitize_thread {
  store i32 1, ptr @x, align 4
  fence seq_cst
  store i32 2, ptr @x, align 4
  ret void
}

; PD-LABEL:    @across_signal_fence(
; DOM-LABEL:   @across_signal_fence(
; DOM-OFF:           call void @__tsan_write4(ptr @x)
; DOM-ON:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-OFF:       call void @__tsan_write4(ptr @x)
; DOM-ON-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; DOM:           store i32 2, ptr @x
define void @across_signal_fence() sanitize_thread {
  store i32 1, ptr @x, align 4
  fence syncscope("singlethread") acquire
  store i32 2, ptr @x, align 4
  ret void
}

; Negative: an atomic store with release ordering.
; DOM-LABEL:   @across_release_store(
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @across_release_store() sanitize_thread {
  store i32 1, ptr @x, align 4
  store atomic i32 1, ptr @flag release, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; Negative: an atomic read-modify-write.
; DOM-LABEL:   @across_rmw(
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @across_rmw() sanitize_thread {
  store i32 1, ptr @x, align 4
  %o = atomicrmw add ptr @flag, i32 1 monotonic
  store i32 2, ptr @x, align 4
  ret void
}

; Negative: malloc and free, whose interceptors run the allocator hooks.
; DOM-LABEL:   @across_malloc_free(
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @across_malloc_free(i64 %n) sanitize_thread {
  store i32 1, ptr @x, align 4
  %p = call ptr @malloc(i64 %n)
  call void @free(ptr %p)
  store i32 2, ptr @x, align 4
  ret void
}
