; Shape 46: memcpy(d, s) was modelled as d pointing to s itself. With s filled
; by a callee (@cfg_new stores @gbuf into it), d then had one "pointee", the
; unescaped block s, and a pointer loaded from d -- really &gbuf -- was judged
; by s and its access elided. A pointer loaded from memory now counts as
; escaped, and the destination's old pointees are stale.
;
; Negatives (the write stays): @copy_unseen; @copy_over_stale, where d first
; held the address of a local; @copy_chars_to_global, where a char array
; holding &l (stored through a cast) is copied into a global: l is published
; (a copy source is not exempt for its type).
; Positive twins: @copy_then_direct writes d itself after the copy (d stays
; local, elided); @copy_chars_to_local copies the same char array into a local
; block, and l stays local (elided).

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@gbuf = global [4 x i32] zeroinitializer, align 4
@gslot = global ptr null, align 8
declare noalias ptr @malloc(i64)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias nocapture writeonly, ptr noalias nocapture readonly, i64, i1 immarg)

define internal ptr @cfg_new() {
  %c = call ptr @malloc(i64 64)
  store ptr @gbuf, ptr %c, align 8
  ret ptr %c
}

; CHECK-LABEL: define void @copy_unseen(
; CHECK: call void @__tsan_write4(ptr %n)
define void @copy_unseen() sanitize_thread {
  %s = call ptr @cfg_new()
  %d = call ptr @malloc(i64 64)
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 64, i1 false)
  %n = load ptr, ptr %d, align 8
  store i32 1, ptr %n, align 4
  ret void
}

; CHECK-LABEL: define void @copy_over_stale(
; CHECK: call void @__tsan_write4(ptr %n)
define void @copy_over_stale() sanitize_thread {
  %l = alloca i32, align 4
  %d = call ptr @malloc(i64 64)
  store ptr %l, ptr %d, align 8
  %s = call ptr @cfg_new()
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 64, i1 false)
  %n = load ptr, ptr %d, align 8
  store i32 1, ptr %n, align 4
  ret void
}

; CHECK-LABEL: define void @copy_then_direct(
; CHECK-NOT: call void @__tsan_write8
; CHECK: ret void
define void @copy_then_direct() sanitize_thread {
  %s = call ptr @cfg_new()
  %d = call ptr @malloc(i64 64)
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 64, i1 false)
  %f = getelementptr inbounds i8, ptr %d, i64 8
  store i64 5, ptr %f, align 8
  ret void
}

; CHECK-LABEL: define void @copy_chars_to_global(
; CHECK: call void @__tsan_write4(ptr %l)
define void @copy_chars_to_global() sanitize_thread {
  %l = alloca i32, align 4
  %buf = alloca [8 x i8], align 8
  store ptr %l, ptr %buf, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr @gslot, ptr %buf, i64 8, i1 false)
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @copy_chars_to_local(
; CHECK-NOT: call void @__tsan_write4(ptr %l)
; CHECK: ret void
define void @copy_chars_to_local() sanitize_thread {
  %l = alloca i32, align 4
  %buf = alloca [8 x i8], align 8
  %d = call ptr @malloc(i64 8)
  store ptr %l, ptr %buf, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %buf, i64 8, i1 false)
  store i32 1, ptr %l, align 4
  ret void
}
