; An opaque call cannot reach main: the C runtime calls it once, before the
; program runs. Under -tsan-whole-program, main counts as named outside the
; program, and Lock Ownership took that for "may be called back", so main's own
; unlock of @m made every opaque call a possible release of @m and @G lost its
; protection (audit A14's S3; a cost, not a lost race). Lock Ownership now
; judges main by its uses under WP, as before. Without WP main's external
; linkage still counts, as ever, so @G is unprotected there. @H is the twin:
; main never releases @m2, so @H is protected in both runs. The mutexes are
; internal: an external mutex is never private without WP, and any opaque
; call would release it, which would hide the difference.

; RUN: rm -rf %t && mkdir -p %t && cd %t
; RUN: opt < %s -passes='print<lock-ownership>' -disable-output 2>&1 | FileCheck %s --check-prefix=OPEN --implicit-check-not='* G'
; RUN: rm -rf %t && mkdir -p %t && cd %t
; RUN: opt < %s -passes='print<lock-ownership>' -disable-output -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt 2>&1 | FileCheck %s --check-prefix=WP

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@m = internal global i64 0, align 8
@m2 = internal global i64 0, align 8
@G = internal global i32 0, align 4
@H = internal global i32 0, align 4
declare void @opaque()
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @pthread_create(ptr, ptr, ptr, ptr)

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
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @w1, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @w1, ptr null)
  %c3 = call i32 @pthread_create(ptr %t, ptr null, ptr @w2, ptr null)
  %c4 = call i32 @pthread_create(ptr %t, ptr null, ptr @w2, ptr null)
  ret i32 0
}

; OPEN:      Protected Global Variables
; OPEN:      * H
; OPEN-NOT:  * G

; WP:        Protected Global Variables
; WP-DAG:    * G
; WP-DAG:    * H
