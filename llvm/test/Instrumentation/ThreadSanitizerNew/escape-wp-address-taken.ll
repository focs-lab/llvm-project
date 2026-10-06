; EA's top-down pass takes a function's arguments from its direct call sites
; only when those are all its callers. Under -tsan-whole-program external
; linkage no longer adds unknown callers, but an address in a table's
; initializer still does: whoever loads it from the table may pass any
; pointer. @in_table's argument escapes and its write is kept. @direct_only is
; the twin, reached only by a direct call passing main's local: under WP its
; write is elided, without WP it is kept (external linkage).

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s --check-prefix=OPEN
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -S | FileCheck %s --check-prefix=WP

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@table = global [1 x ptr] [ptr @in_table], align 8

; OPEN-LABEL: define void @in_table(
; OPEN:       call void @__tsan_write4(ptr %p)
; WP-LABEL:   define void @in_table(
; WP:         call void @__tsan_write4(ptr %p)
define void @in_table(ptr %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}

; OPEN-LABEL: define void @direct_only(
; OPEN:       call void @__tsan_write4(ptr %p)
; WP-LABEL:   define void @direct_only(
; WP-NOT:     call void @__tsan_write4
; WP:         store i32 1, ptr %p, align 4
; WP-NOT:     call void @__tsan_write4
; WP:         ret void
define void @direct_only(ptr %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}

define i32 @main() sanitize_thread {
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  call void @in_table(ptr %a)
  call void @direct_only(ptr %b)
  ret i32 0
}
