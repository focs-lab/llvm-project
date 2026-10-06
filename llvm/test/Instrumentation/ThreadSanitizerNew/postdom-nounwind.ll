; Post-dominance removes the earlier of two accesses only when the path to the
; later one provably completes. A plain call that may unwind leaves the
; function without reaching the later access, and the unwind is not a CFG edge,
; so post-dominance cannot see it: such a call must refuse the removal like a
; call that may not return. Twin: the same call marked nounwind, where the
; earlier write is removed (the later one covers it). Both callees are nosync
; and willreturn, so nothing else blocks. The earlier write sits in a branch,
; so dominance cannot remove the later one first.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0

declare void @may_throw() nosync willreturn
declare void @no_throw() nosync willreturn nounwind

; CHECK-LABEL: define void @unwinds(
; CHECK:       then:
; CHECK:       call void @__tsan_write4(ptr @g)
; CHECK-NEXT:  store i32 1, ptr @g
; CHECK:       {{call|invoke}} void @may_throw()
; CHECK:       join:
; CHECK:       call void @__tsan_write4(ptr @g)
; CHECK-NEXT:  store i32 2, ptr @g
define void @unwinds(i1 %c) sanitize_thread {
entry:
  br i1 %c, label %then, label %join
then:
  store i32 1, ptr @g, align 4
  call void @may_throw()
  br label %join
join:
  store i32 2, ptr @g, align 4
  ret void
}

; CHECK-LABEL: define void @returns(
; CHECK:       then:
; CHECK-NOT:   call void @__tsan_write4{{(_keep)?}}(ptr @g)
; CHECK:       store i32 1, ptr @g
; CHECK:       call void @no_throw()
; CHECK:       join:
; CHECK:       call void @__tsan_write4_keep(ptr @g)
; CHECK-NEXT:  store i32 2, ptr @g
define void @returns(i1 %c) sanitize_thread {
entry:
  br i1 %c, label %then, label %join
then:
  store i32 1, ptr @g, align 4
  call void @no_throw()
  br label %join
join:
  store i32 2, ptr @g, align 4
  ret void
}
