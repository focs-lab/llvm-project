; Shape 42 for LO: a store of the global's own address into it publishes the
; address (head.next = &head); accesses through the loaded pointer are under no
; lock this scan can see, so @head is not protected. @head2 (positive twin)
; stores another global's address under the same lock and stays protected.

; RUN: opt < %s -passes='print<lock-ownership>' -disable-output 2>&1 | FileCheck %s --implicit-check-not='* head{{$}}'

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@m = internal global i64 0, align 8
@head = internal global ptr null, align 8
@head2 = internal global ptr null, align 8
@other = global i32 0, align 4

declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define internal ptr @a(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  store ptr @head, ptr @head, align 8
  store ptr @other, ptr @head2, align 8
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret ptr null
}
define internal ptr @b(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %x = load ptr, ptr @head, align 8
  %y = load ptr, ptr @head2, align 8
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret ptr null
}
define i32 @main() {
  %t = alloca i64, align 8
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @a, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @b, ptr null)
  ret i32 0
}

; CHECK: Protected Global Variables
; CHECK: * head2
