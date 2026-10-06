; A pointer published through integer arithmetic: @pub stores
; inttoptr(ptrtoint(@buf) + phi(ptrtoint %p, 0)) to a global. The object walk
; followed the add's first operand past a phi addend, found @buf and took
; {@buf} for the complete list, so %p escaped nowhere and @caller's write to x
; was elided (audit A14's M1, by reading; the walk's heuristic is BasicAA's).
; Only a constant addend is followed now; this value is unresolvable, Top in
; @pub, and its summary lets the argument escape. @pub_swapped has the add's
; operands swapped: the walk stopped there before too, so @caller_swapped kept
; its check on the parent as well (a positive control for the rest of the path). @caller_const is the twin that
; must stay elided: a constant addend, followed to {@buf}, and x stays local.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s
; OFF pins the old walk behind -tsan-ea-int-add-constant-only=false, used only to measure the cost.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-int-add-constant-only=false -tsan-ea-top-escapes-args=false -S | FileCheck %s --check-prefix=OFF

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@buf = internal global [16 x i8] zeroinitializer, align 16
@g = global ptr null, align 8

define internal void @pub(ptr %p, i1 %c) noinline {
entry:
  %bi = ptrtoint ptr @buf to i64
  %pi = ptrtoint ptr %p to i64
  br i1 %c, label %take, label %join
take:
  br label %join
join:
  %off = phi i64 [ %pi, %take ], [ 0, %entry ]
  %sum = add i64 %bi, %off
  %q = inttoptr i64 %sum to ptr
  store atomic ptr %q, ptr @g monotonic, align 8
  ret void
}

define internal void @pub_swapped(ptr %p, i1 %c) noinline {
entry:
  %bi = ptrtoint ptr @buf to i64
  %pi = ptrtoint ptr %p to i64
  br i1 %c, label %take, label %join
take:
  br label %join
join:
  %off = phi i64 [ %pi, %take ], [ 0, %entry ]
  %sum = add i64 %off, %bi
  %q = inttoptr i64 %sum to ptr
  store atomic ptr %q, ptr @g monotonic, align 8
  ret void
}

; CHECK-LABEL: define void @caller(
; CHECK:         call void @__tsan_write4(ptr %x)
; CHECK-NEXT:    store i32 1, ptr %x, align 4
; OFF-LABEL:   define void @caller(
; OFF-NOT:       call void @__tsan_write4(ptr %x)
; OFF:           store i32 1, ptr %x, align 4
define void @caller(i1 %c) sanitize_thread {
  %x = alloca i32, align 4
  call void @pub(ptr %x, i1 %c)
  store i32 1, ptr %x, align 4
  ret void
}

; CHECK-LABEL: define void @caller_swapped(
; CHECK:         call void @__tsan_write4(ptr %x)
; CHECK-NEXT:    store i32 1, ptr %x, align 4
define void @caller_swapped(i1 %c) sanitize_thread {
  %x = alloca i32, align 4
  call void @pub_swapped(ptr %x, i1 %c)
  store i32 1, ptr %x, align 4
  ret void
}

; The twin that must stay elided: the same shape with a constant addend. The
; walk follows it to {@buf}, a complete list without %p, so x stays local.
define internal void @pub_const(ptr %p) noinline {
  %bi = ptrtoint ptr @buf to i64
  %pi = ptrtoint ptr %p to i64
  %sum = add i64 %bi, 8
  %q = inttoptr i64 %sum to ptr
  store atomic ptr %q, ptr @g monotonic, align 8
  ret void
}

; CHECK-LABEL: define void @caller_const(
; CHECK-NOT:     call void @__tsan_write4(ptr %x)
; CHECK:         store i32 1, ptr %x, align 4
; CHECK-NOT:     call void @__tsan_write4(ptr %x)
; CHECK:         ret void
define void @caller_const() sanitize_thread {
  %x = alloca i32, align 4
  call void @pub_const(ptr %x)
  store i32 1, ptr %x, align 4
  ret void
}
