; -tsan-swmr-thread-roots admits @p, a pointer written in main while a logger
; thread runs and before the reader is created. The pass then drops the checks
; of @p itself, and only those: what @p points to is not the global, and the
; reader's access through it keeps its check (audit A37, pass-level test).
; Without the rule, @p's read is checked (the control).

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/m.ll -passes='module(tsan-module),function(tsan)' -tsan-use-swmr -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -S | FileCheck %s
; RUN: opt < %t/m.ll -passes='module(tsan-module),function(tsan)' -tsan-use-swmr -tsan-whole-program -tsan-external-symbols=%t/ext.txt -S | FileCheck %s --check-prefix=OFF

; CHECK-LABEL: define internal ptr @reader(
; CHECK-NOT:     call void @__tsan_read8(ptr @p)
; CHECK:         call void @__tsan_read4(ptr %q)
; CHECK:         ret ptr null
; OFF-LABEL:   define internal ptr @reader(
; OFF:           call void @__tsan_read8(ptr @p)
; OFF:           call void @__tsan_read4(ptr %q)

;--- ext.txt
# tsan-external-symbols v1

;--- m.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@p = internal global ptr null
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare noalias ptr @malloc(i64)

define internal ptr @logger(ptr %a) sanitize_thread {
  ret ptr null
}

define internal ptr @reader(ptr %a) sanitize_thread {
  %q = load ptr, ptr @p, align 8
  %v = load i32, ptr %q, align 4
  ret ptr null
}

define internal void @init() sanitize_thread {
  %m = call ptr @malloc(i64 4)
  store ptr %m, ptr @p, align 8
  ret void
}

define i32 @main() sanitize_thread {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}
