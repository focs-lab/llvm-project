; Under -tsan-whole-program, main must keep a caller outside the program: the
; C runtime calls it, and glibc's environ is its envp. EA's top-down pass took
; main for a function without callers, so its arguments were "not escaped",
; and main's write to envp[0] was elided while a thread read environ[0]
; (A11's M2, reproduced end to end on 26 Sep: stock 7/10, EA+WP 0/10). The
; write is kept now, with and without WP, and so is the callee variant: main
; hands envp to @write_env, which writes envp[0] itself. @helper, an internal
; function only main calls with its local, is elided in both runs.
; @ext_helper is the twin that shows WP at work: external, called only by main
; with a local, it keeps its write without WP (external linkage) and loses it
; under WP, which main's own arguments must not.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s --check-prefix=OPEN
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -S | FileCheck %s --check-prefix=WP

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@str = private unnamed_addr constant [4 x i8] c"X=1\00", align 1

; OPEN-LABEL: define internal void @helper(
; OPEN-NOT:     call void @__tsan_write4
; OPEN:         ret void
; WP-LABEL:   define internal void @helper(
; WP-NOT:       call void @__tsan_write4
; WP:           store i32 1, ptr %p, align 4
; WP-NOT:       call void @__tsan_write4
; WP:           ret void
define internal void @helper(ptr %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}

; OPEN-LABEL: define internal void @write_env(
; OPEN:         call void @__tsan_write8(ptr %e)
; OPEN-NEXT:    store ptr @str, ptr %e, align 8
; WP-LABEL:   define internal void @write_env(
; WP:           call void @__tsan_write8(ptr %e)
; WP-NEXT:      store ptr @str, ptr %e, align 8
define internal void @write_env(ptr %e) sanitize_thread {
  store ptr @str, ptr %e, align 8
  ret void
}

; OPEN-LABEL: define void @ext_helper(
; OPEN:         call void @__tsan_write4(ptr %p)
; OPEN-NEXT:    store i32 2, ptr %p, align 4
; WP-LABEL:   define void @ext_helper(
; WP-NOT:       call void @__tsan_write4
; WP:           store i32 2, ptr %p, align 4
; WP-NOT:       call void @__tsan_write4
; WP:           ret void
define void @ext_helper(ptr %p) sanitize_thread {
  store i32 2, ptr %p, align 4
  ret void
}

; OPEN-LABEL: define i32 @main(
; OPEN:         call void @__tsan_write8(ptr %envp)
; OPEN-NEXT:    store ptr @str, ptr %envp, align 8
; WP-LABEL:   define i32 @main(
; WP:           call void @__tsan_write8(ptr %envp)
; WP-NEXT:      store ptr @str, ptr %envp, align 8
define i32 @main(i32 %argc, ptr %argv, ptr %envp) sanitize_thread {
  %l = alloca i32, align 4
  %l2 = alloca i32, align 4
  call void @helper(ptr %l)
  call void @write_env(ptr %envp)
  call void @ext_helper(ptr %l2)
  store ptr @str, ptr %envp, align 8
  ret i32 0
}
