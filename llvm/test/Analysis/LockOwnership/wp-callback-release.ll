; A lock is held across an opaque call only if nothing that call can reach
; releases it. Under -tsan-whole-program external linkage no longer makes a
; function reachable from an opaque call, but an address in a table's
; initializer still does: @opaque may call @rel_cb, which unlocks @m, so @G
; written after the call is not protected. @rel_direct is the twin: it unlocks
; @m2 but its address is never taken, so under WP @H stays protected; without
; WP its external linkage makes it a possible callback, and nothing is.

; RUN: rm -rf %t && mkdir -p %t && cd %t
; RUN: opt < %s -passes='print<lock-ownership>' -disable-output 2>&1 | FileCheck %s --check-prefix=OPEN --implicit-check-not='* G' --implicit-check-not='* H'
; RUN: rm -rf %t && mkdir -p %t && cd %t
; RUN: opt < %s -passes='print<lock-ownership>' -disable-output -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt 2>&1 | FileCheck %s --check-prefix=WP --implicit-check-not='* G'

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@m = global i64 0, align 8
@m2 = global i64 0, align 8
@G = internal global i32 0, align 4
@H = internal global i32 0, align 4
@table = global [1 x ptr] [ptr @rel_cb], align 8
declare void @opaque()
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define void @rel_cb() {
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret void
}

define void @rel_direct() {
  %u = call i32 @pthread_mutex_unlock(ptr @m2)
  ret void
}

define internal ptr @w1(ptr %a) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  call void @opaque()
  store i32 1, ptr @G, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret ptr null
}

define internal ptr @w2(ptr %a) {
  %l = call i32 @pthread_mutex_lock(ptr @m2)
  call void @opaque()
  store i32 2, ptr @H, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m2)
  ret ptr null
}

define i32 @main() {
  %t = alloca i64, align 8
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @w1, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @w1, ptr null)
  %c3 = call i32 @pthread_create(ptr %t, ptr null, ptr @w2, ptr null)
  %c4 = call i32 @pthread_create(ptr %t, ptr null, ptr @w2, ptr null)
  ret i32 0
}

; OPEN:      Protected Global Variables
; OPEN-NEXT: ===
; OPEN-NEXT: (empty)

; WP:        Protected Global Variables
; WP:        * H
