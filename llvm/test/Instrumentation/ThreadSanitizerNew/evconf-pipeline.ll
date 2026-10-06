; -tsan-evconf-spec with the pipeline order: the latch goes in at pipeline
; start (tsan-evconf-latch), before the inliner copies a static lend function
; with one call site into its caller (A35 H1: lru_crawler_set_client). The
; caller keeps the store after inlining, the unit defines the site symbol, and
; a unit that reads the guard references it, so a lost site fails the link.
; Without the latch pass the TSan pass finds no lend function left to latch
; (the twin: the store is lost, which is what the site reference catches).

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/lend.ll -passes='tsan-evconf-latch,cgscc(inline),module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -S | FileCheck %s --check-prefix=LATCH
; RUN: opt < %t/lend.ll -passes='cgscc(inline),module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -S | FileCheck %s --check-prefix=LOST
; RUN: opt < %t/reader.ll -passes='tsan-evconf-latch,module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -S | FileCheck %s --check-prefix=READ

; LATCH:     @__tsan_evconf_site.lend_static = constant i8 1
; LATCH-LABEL: define void @handler(
; LATCH:     store atomic i32 1, ptr @__tsan_evconf_latch seq_cst, align 4, !nosanitize !{{[0-9]+}}, !tsan.evconf.latch
; LATCH-NOT: __tsan_atomic32_store(ptr @__tsan_evconf_latch
; LATCH-NOT: define internal void @lend_static(

; LOST-NOT:  @__tsan_evconf_site.lend_static = constant
; LOST-LABEL: define void @handler(
; LOST-NOT:  store atomic i32 1, ptr @__tsan_evconf_latch
; LOST:      ret void

; READ:      @__tsan_evconf_site.lend_static = external constant i8
; READ:      @__tsan_evconf_sites = private constant [1 x ptr] [ptr @__tsan_evconf_site.lend_static]
; READ:      @llvm.used = {{.*}}@__tsan_evconf_sites

;--- spec.txt
struct conn
field 168
latch lend_static

;--- lend.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@lent = global ptr null

define internal void @lend_static(ptr %c) sanitize_thread {
  store ptr %c, ptr @lent, align 8
  ret void
}

define void @handler(ptr %c) sanitize_thread {
  call void @lend_static(ptr %c)
  ret void
}

;--- reader.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

define void @parse(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %b = load i8, ptr %rb, align 1, !tbaa !5
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168}
!4 = !{!3, !2, i64 168}
!5 = !{!1, !1, i64 0}
