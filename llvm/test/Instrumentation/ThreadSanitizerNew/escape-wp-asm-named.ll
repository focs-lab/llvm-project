; Under -tsan-whole-program, a function the module's assembler text names
; (.symver, an asm alias) is reachable from code the IR does not show, as STC,
; SWMR and Lock Ownership already assume. EA's top-down pass did not ask, so it
; took @asm_named's only direct call for all of them and elided the write
; through its argument (A11's S4, A13). @plain is the twin: named by nothing,
; called only with main's local, and its write stays elided under WP.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

module asm ".symver asm_named, asm_named@@VERS_1"

; CHECK-LABEL: define void @asm_named(
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NEXT:    store i32 1, ptr %p, align 4
define void @asm_named(ptr %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}

; CHECK-LABEL: define void @plain(
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         store i32 2, ptr %p, align 4
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         ret void
define void @plain(ptr %p) sanitize_thread {
  store i32 2, ptr %p, align 4
  ret void
}

define i32 @main() sanitize_thread {
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  call void @asm_named(ptr %a)
  call void @plain(ptr %b)
  ret i32 0
}
