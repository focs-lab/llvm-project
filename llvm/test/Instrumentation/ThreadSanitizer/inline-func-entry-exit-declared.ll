; A module that declares __tsan_func_entry/__tsan_func_exit itself without
; nounwind (the Java interface tests' java.h does): EscapeEnumerator turns the
; pass's calls into invokes, and -tsan-inline-func-entry-exit leaves those as
; they are instead of rewriting the calls it no longer has.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-func-entry-exit -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4
declare void @__tsan_func_entry(i64)
declare void @__tsan_func_exit()

define void @f() sanitize_thread {
entry:
  store i32 1, ptr @g, align 4
  ret void
}

; CHECK-LABEL: define void @f(
; CHECK:         invoke void @__tsan_func_entry(ptr %{{.*}})
; CHECK:         invoke void @__tsan_func_exit()
; CHECK:         ret void
; CHECK:         landingpad
; The cleanup pad's exit is EscapeEnumerator's own call, made after the
; invokes: that one is rewritten.
; CHECK:         br i1 %tsan.tpart.end,
; CHECK:         call void @__tsan_func_exit()
; CHECK:         store volatile i64 2, ptr
; CHECK:         resume
