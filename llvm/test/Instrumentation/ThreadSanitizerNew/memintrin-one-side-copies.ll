; -tsan-memintrin-one-side's local-source rule in a function that LO-OBJ-G gave
; a plain copy (audit A42 L4). Each copy repeats an alloca's uses, so capture
; tracking's use limit is scaled by "tsan-lo-obj-copies", as in the pass's and
; escape analysis's other capture queries; running out of uses answers
; "captured" and keeps the check. The limit is 4 here and the local has 6
; uses, none of which captures it.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-memintrin-one-side -capture-tracking-max-uses-to-explore=4 -S | FileCheck %s

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

@dst = global [64 x i8] zeroinitializer, align 16

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @ext(ptr)

; Two copies: 6 uses are within the scaled limit of 8, so the source check is
; dropped.
; CHECK-LABEL: define void @copies2(
; CHECK: @__tsan_memcpy_nosrc(ptr @dst, ptr %a, i64 16)
define void @copies2() sanitize_thread "tsan-lo-obj-copies"="2" {
  %a = alloca [16 x i8], align 16
  %v1 = load i8, ptr %a, align 1
  %v2 = load i8, ptr %a, align 1
  %v3 = load i8, ptr %a, align 1
  %v4 = load i8, ptr %a, align 1
  %v5 = load i8, ptr %a, align 1
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %a, i64 16, i1 false)
  ret void
}

; Twin: one copy, the same 6 uses exceed the limit of 4; the check stays.
; CHECK-LABEL: define void @copies1(
; CHECK: @__tsan_memcpy(ptr @dst, ptr %a, i64 16)
define void @copies1() sanitize_thread {
  %a = alloca [16 x i8], align 16
  %v1 = load i8, ptr %a, align 1
  %v2 = load i8, ptr %a, align 1
  %v3 = load i8, ptr %a, align 1
  %v4 = load i8, ptr %a, align 1
  %v5 = load i8, ptr %a, align 1
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %a, i64 16, i1 false)
  ret void
}

; Twin: two copies, but the address escapes to an opaque call; the check stays.
; CHECK-LABEL: define void @copies2_escaped(
; CHECK: @__tsan_memcpy(ptr @dst, ptr %a, i64 16)
define void @copies2_escaped() sanitize_thread "tsan-lo-obj-copies"="2" {
  %a = alloca [16 x i8], align 16
  %v1 = load i8, ptr %a, align 1
  %v2 = load i8, ptr %a, align 1
  %v3 = load i8, ptr %a, align 1
  call void @ext(ptr %a)
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %a, i64 16, i1 false)
  ret void
}
