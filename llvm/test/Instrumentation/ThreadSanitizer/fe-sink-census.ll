; -tsan-fe-sink-census (measurement only): with N1's inline hit tests, a function whose only runtime calls are the
; tests' miss calls is a leaf; a call in the entry block makes it entry-report; a call elsewhere makes it sinkable,
; and its accesses are "pre" where a path from the entry reaches them without passing a call, "post" otherwise.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-fe-sink-census -disable-output 2>&1 | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4
@h = global i32 0, align 4
declare void @ext()

; CHECK: FESINK{{[[:space:]]}}leaf{{[[:space:]]}}leaf{{[[:space:]]}}2{{[[:space:]]}}0{{[[:space:]]}}2
; CHECK-NEXT: FESINKACC{{[[:space:]]}}leaf{{[[:space:]]}}?{{[[:space:]]}}leaf{{[[:space:]]}}entry
; CHECK-NEXT: FESINKACC{{[[:space:]]}}leaf{{[[:space:]]}}?{{[[:space:]]}}leaf{{[[:space:]]}}entry
define i32 @leaf(ptr %p) sanitize_thread {
entry:
  %v = load i32, ptr %p, align 4
  store i32 %v, ptr @g, align 4
  ret i32 %v
}

; CHECK: FESINK{{[[:space:]]}}entry_report{{[[:space:]]}}entry-report{{[[:space:]]}}1{{[[:space:]]}}1{{[[:space:]]}}1
; CHECK-NEXT: FESINKACC{{[[:space:]]}}post{{[[:space:]]}}?{{[[:space:]]}}entry_report{{[[:space:]]}}entry
define void @entry_report(ptr %p) sanitize_thread {
entry:
  call void @ext()
  store i32 1, ptr %p, align 4
  ret void
}

; CHECK: FESINK{{[[:space:]]}}sinkable{{[[:space:]]}}sinkable{{[[:space:]]}}3{{[[:space:]]}}1{{[[:space:]]}}3
; CHECK-DAG: FESINKACC{{[[:space:]]}}pre{{[[:space:]]}}?{{[[:space:]]}}sinkable
; CHECK-DAG: FESINKACC{{[[:space:]]}}post{{[[:space:]]}}?{{[[:space:]]}}sinkable
; CHECK-DAG: FESINKACC{{[[:space:]]}}pre{{[[:space:]]}}?{{[[:space:]]}}sinkable
define void @sinkable(ptr %p, i1 %c) sanitize_thread {
entry:
  store i32 1, ptr %p, align 4
  br i1 %c, label %call, label %done
call:
  call void @ext()
  store i32 2, ptr @h, align 4
  br label %done
done:
  store i32 3, ptr @g, align 4
  ret void
}
