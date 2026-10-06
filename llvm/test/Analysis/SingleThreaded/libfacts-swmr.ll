; SWMR and library calls (TsanLibFacts.def, ArgMemOnly and WritesArgs). A
; call that touches only the memory its arguments reach and keeps no pointer
; is a read of a global it is handed, or a write through the arguments the row
; says it may write. Each global below differs from @rd in one thing:
;
;   @rd       strlen and memcpy's source in the worker: reads only -> read-only.
;   @wr_st    memset before the thread starts: a single-threaded write -> read-only.
;   @wr_mt    memset in the worker: a write while threads run -> not read-only.
;   @dst_mt   memcpy's destination in the worker -> not read-only.
;   @ret_used strchr in the worker with its result used: the pointer it returns
;             points into the global and leaves this analysis's sight -> not.
;   @ret_dead strchr with the result unused -> read-only.
;   @endptr   strtol in the worker: it stores a pointer into the string through
;             its end pointer, so it is not ArgMemOnly -> not read-only.
;   @unknown  an unknown external in the worker -> not read-only (as before).

; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --implicit-check-not=wr_mt --implicit-check-not=dst_mt --implicit-check-not=ret_used --implicit-check-not=endptr --implicit-check-not=unknown

; The table's off switch restores the old rule -- every call handed a global's
; address is an escape -- so none of them is read-only.
; RUN: opt < %s -passes='print<single-threaded>' -disable-output -tsan-lib-facts=false 2>&1 | FileCheck %s --check-prefix=OFF --implicit-check-not=rd --implicit-check-not=wr_st --implicit-check-not=ret_dead
; OFF: Read-Only Globals

; CHECK: Read-Only Globals
; CHECK-DAG: rd
; CHECK-DAG: wr_st
; CHECK-DAG: ret_dead

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@rd = internal global [16 x i8] zeroinitializer
@wr_st = internal global [16 x i8] zeroinitializer
@wr_mt = internal global [16 x i8] zeroinitializer
@dst_mt = internal global [16 x i8] zeroinitializer
@ret_used = internal global [16 x i8] zeroinitializer
@ret_dead = internal global [16 x i8] zeroinitializer
@endptr = internal global [16 x i8] zeroinitializer
@unknown = internal global [16 x i8] zeroinitializer

declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i64 @strlen(ptr)
declare ptr @memcpy(ptr, ptr, i64)
declare ptr @memset(ptr, i32, i64)
declare ptr @strchr(ptr, i32)
declare i64 @strtol(ptr, ptr, i32)
declare void @opaque_reader(ptr)

define internal ptr @worker(ptr %arg) {
entry:
  %local = alloca [16 x i8], align 1
  %end = alloca ptr, align 8
  %n = call i64 @strlen(ptr @rd)
  %c1 = call ptr @memcpy(ptr %local, ptr @rd, i64 16)
  %c2 = call ptr @memset(ptr @wr_mt, i32 0, i64 16)
  %c3 = call ptr @memcpy(ptr @dst_mt, ptr %local, i64 16)
  %p = call ptr @strchr(ptr @ret_used, i32 47)
  store i8 0, ptr %p, align 1
  %q = call ptr @strchr(ptr @ret_dead, i32 47)
  %v = call i64 @strtol(ptr @endptr, ptr %end, i32 10)
  call void @opaque_reader(ptr @unknown)
  ret ptr null
}

define i32 @main() {
entry:
  %t = alloca i64, align 8
  %c = call ptr @memset(ptr @wr_st, i32 1, i64 16)
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret i32 0
}
