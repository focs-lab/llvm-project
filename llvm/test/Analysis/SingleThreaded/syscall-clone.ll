; syscall(2) is on STC's thread-free list, but syscall(SYS_clone, ...) and
; syscall(SYS_clone3, ...) start a thread. Each call is judged by its number:
; @calls_gettid (SYS_gettid, 186) starts none; @calls_clone (56),
; @calls_clone3 (435) and @calls_variable (a number not known at compile time)
; may start a thread. The first differs from each of the others in the
; number alone.

; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s

; CHECK-LABEL: Thread Creator Functions
; CHECK-NOT: calls_gettid
; CHECK-DAG: {{^ }}calls_clone{{ *$}}
; CHECK-DAG: {{^ }}calls_clone3{{ *$}}
; CHECK-DAG: calls_variable
; CHECK-LABEL: Multi-Threaded Functions
; CHECK-NOT: calls_gettid
; CHECK-LABEL: Single-Threaded Functions
; CHECK: calls_gettid
; CHECK-LABEL: Unclassified Functions

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare i64 @syscall(i64, ...)

define internal i64 @calls_gettid() {
  %r = call i64 (i64, ...) @syscall(i64 186)
  ret i64 %r
}

define internal i64 @calls_clone() {
  %r = call i64 (i64, ...) @syscall(i64 56, i64 0, ptr null, ptr null, ptr null, i64 0)
  ret i64 %r
}

define internal i64 @calls_clone3() {
  %r = call i64 (i64, ...) @syscall(i64 435, ptr null, i64 88)
  ret i64 %r
}

define internal i64 @calls_variable(i64 %n) {
  %r = call i64 (i64, ...) @syscall(i64 %n)
  ret i64 %r
}

define i32 @main(i32 %argc) {
  %a = call i64 @calls_gettid()
  %n = sext i32 %argc to i64
  %b = call i64 @calls_variable(i64 %n)
  %c = call i64 @calls_clone()
  %d = call i64 @calls_clone3()
  ret i32 0
}
