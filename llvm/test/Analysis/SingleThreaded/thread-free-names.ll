; A project can vouch for names on top of the built-in thread-free list:
; -tsan-thread-free-names=a,b makes a call to @a or @b not a thread creation.
; The default answer for an unknown external stays "may create a thread", and
; a known creator cannot be vouched away. The built-in list knows the glibc
; names STC-WL found (getsubopt, __getdelim, preadv) and preadv's siblings;
; @preadv_like, an unknown name next to them, still may create a thread.

; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --check-prefix=DEFAULT
; RUN: opt < %s -passes='print<single-threaded>' -disable-output -tsan-thread-free-names=event_get_version,event_init,pthread_create 2>&1 | FileCheck %s --check-prefix=VOUCHED

; DEFAULT-LABEL: Thread Creator Functions
; DEFAULT-NOT: calls_glibc
; DEFAULT-DAG: calls_libevent
; DEFAULT-DAG: spawner
; DEFAULT-DAG: calls_unknown
; DEFAULT-LABEL: Multi-Threaded Functions
; DEFAULT-NOT: calls_glibc
; DEFAULT-LABEL: Single-Threaded Functions
; DEFAULT: calls_glibc
; DEFAULT-LABEL: Unclassified Functions
; VOUCHED-LABEL: Thread Creator Functions
; VOUCHED-NOT: calls_libevent
; VOUCHED: spawner
; VOUCHED-LABEL: Multi-Threaded Functions
; VOUCHED-LABEL: Single-Threaded Functions
; VOUCHED: calls_libevent
; VOUCHED-LABEL: Unclassified Functions

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

declare ptr @event_get_version()
declare ptr @event_init()
declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define internal ptr @worker(ptr %a) {
  ret ptr null
}
define internal void @calls_libevent() {
  %v = call ptr @event_get_version()
  %b = call ptr @event_init()
  ret void
}
declare i32 @getsubopt(ptr, ptr, ptr)
declare i64 @__getdelim(ptr, ptr, i32, ptr)
declare i64 @preadv(i32, ptr, i32, i64)
declare i64 @preadv64(i32, ptr, i32, i64)
declare i64 @pwritev(i32, ptr, i32, i64)
declare i64 @pwritev64(i32, ptr, i32, i64)
declare i64 @preadv_like(i32, ptr, i32, i64)
define internal void @calls_glibc(ptr %o, ptr %t, ptr %v, ptr %l, ptr %n, ptr %f) {
  %a = call i32 @getsubopt(ptr %o, ptr %t, ptr %v)
  %b = call i64 @__getdelim(ptr %l, ptr %n, i32 10, ptr %f)
  %c = call i64 @preadv(i32 3, ptr %v, i32 1, i64 0)
  %d = call i64 @preadv64(i32 3, ptr %v, i32 1, i64 0)
  %e = call i64 @pwritev(i32 3, ptr %v, i32 1, i64 0)
  %g = call i64 @pwritev64(i32 3, ptr %v, i32 1, i64 0)
  ret void
}
define internal void @calls_unknown(ptr %v) {
  %c = call i64 @preadv_like(i32 3, ptr %v, i32 1, i64 0)
  ret void
}
define internal void @spawner() {
  %t = alloca i64, align 8
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret void
}
define i32 @main() {
  %buf = alloca [6 x ptr], align 8
  call void @calls_glibc(ptr %buf, ptr %buf, ptr %buf, ptr %buf, ptr %buf, ptr %buf)
  call void @calls_libevent()
  call void @spawner()
  call void @calls_unknown(ptr %buf)
  ret i32 0
}
