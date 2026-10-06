; A thread created inside an ignore-sync region is not ordered after its
; creator: TSan's ThreadCreate releases nothing under ignore_sync. So main's
; prefix before the creation is not single-threaded with respect to the
; child, and @g, written there and read by the child, is not read-only once
; the child runs: stock reports the race. In a module that opens such a
; region, neither the single-threaded analysis nor SWMR concludes anything,
; and the active-thread-count guard is not emitted: main's write before the
; creation would run with the count at one and be skipped. plain.ll is the
; control, the same module without the region.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: opt < %t/ignore.ll -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -S | FileCheck %s --check-prefix=IGNORE-STC
; RUN: opt < %t/ignore.ll -passes='module(tsan-module),function(tsan)' -tsan-use-swmr -S | FileCheck %s --check-prefix=IGNORE-SWMR
; RUN: opt < %t/plain.ll -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -S | FileCheck %s --check-prefix=PLAIN-STC
; RUN: opt < %t/plain.ll -passes='module(tsan-module),function(tsan)' -tsan-use-swmr -S | FileCheck %s --check-prefix=PLAIN-SWMR
; RUN: opt < %t/ignore.ll -passes='module(tsan-module),function(tsan)' -tsan-use-active-thread-count -S | FileCheck %s --check-prefix=IGNORE-DYN
; RUN: opt < %t/plain.ll -passes='module(tsan-module),function(tsan)' -tsan-use-active-thread-count -S | FileCheck %s --check-prefix=PLAIN-DYN

; IGNORE-STC-LABEL: @main
; IGNORE-STC: call void @__tsan_write4(ptr @g)
; IGNORE-STC: ret i32 0
; IGNORE-SWMR-LABEL: @worker
; IGNORE-SWMR: call void @__tsan_read4(ptr @g)
; IGNORE-SWMR: ret ptr null
; PLAIN-STC-LABEL: @main
; PLAIN-STC-NOT: call void @__tsan_write4(ptr @g)
; PLAIN-STC: ret i32 0
; PLAIN-SWMR-LABEL: @worker
; PLAIN-SWMR-NOT: call void @__tsan_read4(ptr @g)
; PLAIN-SWMR: ret ptr null
; IGNORE-DYN-LABEL: @main
; IGNORE-DYN-NOT: @__tsan_active_thread_count
; IGNORE-DYN: call void @__tsan_write4(ptr @g)
; IGNORE-DYN-NOT: @__tsan_active_thread_count
; IGNORE-DYN: ret i32 0
; PLAIN-DYN-LABEL: @main
; PLAIN-DYN: load atomic i32, ptr @__tsan_active_thread_count monotonic
; PLAIN-DYN: call void @__tsan_write4(ptr @g)
; PLAIN-DYN: ret i32 0

;--- ignore.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
@g = internal global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @AnnotateIgnoreSyncBegin(ptr, i32)
declare void @AnnotateIgnoreSyncEnd(ptr, i32)
define internal ptr @worker(ptr %a) sanitize_thread {
  %v = load i32, ptr @g, align 4
  ret ptr null
}
define i32 @main() sanitize_thread {
  %t = alloca i64, align 8
  store i32 1, ptr @g, align 4
  call void @AnnotateIgnoreSyncBegin(ptr null, i32 0)
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  call void @AnnotateIgnoreSyncEnd(ptr null, i32 0)
  ret i32 0
}

;--- plain.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
@g = internal global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @worker(ptr %a) sanitize_thread {
  %v = load i32, ptr @g, align 4
  ret ptr null
}
define i32 @main() sanitize_thread {
  %t = alloca i64, align 8
  store i32 1, ptr @g, align 4
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret i32 0
}
