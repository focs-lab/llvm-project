; LO and the shared library-facts table (TsanLibFacts.def, NoLockRel). A call
; to a library function the table says releases no lock and runs no program
; code leaves an external mutex held. strverscmp is not on TLI's list, so
; before the table it was opaque and ended the critical section. The twins
; differ in one thing each: @mis_data's critical section calls rawmemchr
; declared with three parameters (the table's row has two: the prototype check
; refuses it), and @unk_data's calls a name the table does not have -- both
; are opaque, so their data is unprotected.

; RUN: opt < %s -passes='print<lock-ownership>' -disable-output 2>&1 | FileCheck %s --implicit-check-not='* mis_data' --implicit-check-not='* unk_data'

; The table's off switch makes strverscmp opaque again: @lib_data unprotected.
; RUN: opt < %s -passes='print<lock-ownership>' -disable-output -tsan-lib-facts=false 2>&1 | FileCheck %s --check-prefix=OFF --implicit-check-not='* lib_data'
; OFF: Protected Global Variables

; CHECK: Protected Global Variables
; CHECK: * lib_data

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@m = global i64 0, align 8
@s = internal global [8 x i8] zeroinitializer
@lib_data = internal global i32 0, align 4
@mis_data = internal global i32 0, align 4
@unk_data = internal global i32 0, align 4

declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @strverscmp(ptr, ptr)
declare i32 @rawmemchr(ptr, i32, i32)
declare i32 @strverscmq(ptr, ptr)

define internal ptr @lib_a(ptr %a) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %r = call i32 @strverscmp(ptr @s, ptr @s)
  store i32 1, ptr @lib_data, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret ptr null
}
define internal ptr @mis_a(ptr %a) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %r = call i32 @rawmemchr(ptr @s, i32 0, i32 1)
  store i32 1, ptr @mis_data, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret ptr null
}
define internal ptr @unk_a(ptr %a) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %r = call i32 @strverscmq(ptr @s, ptr @s)
  store i32 1, ptr @unk_data, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret ptr null
}
define internal ptr @others(ptr %a) {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  store i32 2, ptr @lib_data, align 4
  store i32 2, ptr @mis_data, align 4
  store i32 2, ptr @unk_data, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret ptr null
}

define i32 @main() {
  %t = alloca i64, align 8
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @lib_a, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @mis_a, ptr null)
  %c3 = call i32 @pthread_create(ptr %t, ptr null, ptr @unk_a, ptr null)
  %c4 = call i32 @pthread_create(ptr %t, ptr null, ptr @others, ptr null)
  ret i32 0
}
