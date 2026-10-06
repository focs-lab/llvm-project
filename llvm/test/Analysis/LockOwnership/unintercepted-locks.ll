; Only a lock the TSan runtime intercepts orders anything in stock TSan. C11's
; mtx_lock and OpenMP's omp_set_lock are not intercepted, so stock reports two
; threads' writes to @G under an mtx_t, and to @O under an omp_lock_t. Counting
; them as locks made both globals protected, and their instrumentation was
; dropped with the reports. @H, under a pthread mutex, is the control.

; RUN: opt < %s -passes='print<lock-ownership>' -disable-output 2>&1 | FileCheck %s --implicit-check-not='* G' --implicit-check-not='* O'

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

@mtx = global i64 0, align 8
@olk = global i64 0, align 8
@m = global i64 0, align 8
@G = internal global i32 0, align 4
@O = internal global i32 0, align 4
@H = internal global i32 0, align 4
declare i32 @mtx_lock(ptr)
declare i32 @mtx_unlock(ptr)
declare void @omp_set_lock(ptr)
declare void @omp_unset_lock(ptr)
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define internal ptr @w1(ptr %a) {
  %l = call i32 @mtx_lock(ptr @mtx)
  store i32 1, ptr @G, align 4
  %u = call i32 @mtx_unlock(ptr @mtx)
  ret ptr null
}

define internal ptr @w2(ptr %a) {
  call void @omp_set_lock(ptr @olk)
  store i32 2, ptr @O, align 4
  call void @omp_unset_lock(ptr @olk)
  ret ptr null
}

define internal ptr @w3(ptr %a) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  store i32 3, ptr @H, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret ptr null
}

define i32 @main() {
  %t = alloca i64, align 8
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @w1, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @w1, ptr null)
  %c3 = call i32 @pthread_create(ptr %t, ptr null, ptr @w2, ptr null)
  %c4 = call i32 @pthread_create(ptr %t, ptr null, ptr @w2, ptr null)
  %c5 = call i32 @pthread_create(ptr %t, ptr null, ptr @w3, ptr null)
  %c6 = call i32 @pthread_create(ptr %t, ptr null, ptr @w3, ptr null)
  ret i32 0
}

; CHECK: Protected Global Variables
; CHECK-DAG: * H
