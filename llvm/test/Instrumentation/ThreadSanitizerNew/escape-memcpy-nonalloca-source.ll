; A memcpy copies the source's bytes, pointers included, into the destination.
; Only a pointer-typed alloca source was modelled: a source that arrived as an
; argument, or one on the heap, was not followed at all, so publishing the copy
; did not publish what the copied pointer pointed to. `memcpy(&g, c, n)` in a
; callee whose c held &buf left buf local in the caller, and the caller's later
; store to buf was elided while a thread wrote it through g (shape 24).
; Controls: an alloca source (already modelled) stays instrumented, and a copy
; into a destination that never escapes publishes nothing.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

@g = global [8 x i8] zeroinitializer, align 8
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare noalias ptr @malloc(i64)

define internal void @set(ptr %c) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @g, ptr %c, i64 8, i1 false)
  ret void
}

; The source slot reaches the copy as an argument.
define void @arg_source() sanitize_thread {
; CHECK-LABEL: @arg_source
; CHECK:       @set(ptr %c)
; CHECK:       call void @__tsan_write4(ptr %buf)
; CHECK-NEXT:  store i32 1, ptr %buf
  %buf = alloca i32, align 4
  %c = alloca ptr, align 8
  store ptr %buf, ptr %c, align 8
  call void @set(ptr %c)
  store i32 1, ptr %buf, align 4
  ret void
}

; The source slot is on the heap.
define void @heap_source() sanitize_thread {
; CHECK-LABEL: @heap_source
; CHECK:       call void @__tsan_write4(ptr %buf)
; CHECK-NEXT:  store i32 1, ptr %buf
  %buf = alloca i32, align 4
  %h = call ptr @malloc(i64 8)
  store ptr %buf, ptr %h, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr @g, ptr %h, i64 8, i1 false)
  store i32 1, ptr %buf, align 4
  ret void
}

; Control: an alloca source, modelled before this change.
define void @alloca_source() sanitize_thread {
; CHECK-LABEL: @alloca_source
; CHECK:       call void @__tsan_write4(ptr %buf)
; CHECK-NEXT:  store i32 1, ptr %buf
  %buf = alloca i32, align 4
  %c = alloca ptr, align 8
  store ptr %buf, ptr %c, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr @g, ptr %c, i64 8, i1 false)
  store i32 1, ptr %buf, align 4
  ret void
}

; Control: the copy goes to a local that is never published, so buf stays
; local and its store needs no instrumentation.
define void @private_destination() sanitize_thread {
; CHECK-LABEL: @private_destination
; CHECK-NOT:   call void @__tsan_write4(ptr %buf)
; CHECK:       store i32 1, ptr %buf
  %buf = alloca i32, align 4
  %h = call ptr @malloc(i64 8)
  %d = alloca ptr, align 8
  store ptr %buf, ptr %h, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %h, i64 8, i1 false)
  store i32 1, ptr %buf, align 4
  ret void
}
