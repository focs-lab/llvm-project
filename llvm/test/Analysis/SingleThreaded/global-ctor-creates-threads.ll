; A static constructor of this module runs before main. If it starts a
; thread, main is multi-threaded from its first instruction, and so is
; everything main calls. The control's constructor only stores.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: opt < %t/spawn.ll -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --check-prefix=SPAWN
; RUN: opt < %t/spawn.ll -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -S | FileCheck %s --check-prefix=SPAWN-IR
; RUN: opt < %t/plain.ll -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --check-prefix=PLAIN
; RUN: opt < %t/plain.ll -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -S | FileCheck %s --check-prefix=PLAIN-IR
; RUN: opt < %t/empty.ll -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --check-prefix=PLAIN

; (empty.ll: a null constructor entry and a declared creator that is never
; called -- nothing runs before main.)
; SPAWN-LABEL: Thread Creator Functions
; SPAWN: ctor
; SPAWN-LABEL: Multi-Threaded Functions
; SPAWN: from_main
; SPAWN-LABEL: Single-Threaded Functions
; SPAWN-NOT: from_main
; SPAWN-LABEL: Unclassified Functions
; SPAWN-IR-LABEL: @main
; SPAWN-IR: call void @__tsan_write4(ptr @g)
; SPAWN-IR: ret i32 0
; PLAIN-LABEL: Single-Threaded Functions
; PLAIN: from_main
; PLAIN-LABEL: Unclassified Functions
; PLAIN-IR-LABEL: @main
; PLAIN-IR-NOT: call void @__tsan_write4(ptr @g)
; PLAIN-IR: ret i32 0

;--- spawn.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
@g = global i32 0, align 4
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @ctor, ptr null }]
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @worker(ptr %a) {
  store i32 2, ptr @g, align 4
  ret ptr null
}
define internal void @ctor() {
  %t = alloca i64, align 8
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret void
}
define internal void @from_main() {
  store i32 3, ptr @g, align 4
  ret void
}
define i32 @main() sanitize_thread {
  store i32 1, ptr @g, align 4
  call void @from_main()
  ret i32 0
}

;--- plain.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
@g = global i32 0, align 4
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @ctor, ptr null }]
define internal void @ctor() {
  store i32 2, ptr @g, align 4
  ret void
}
define internal void @from_main() {
  store i32 3, ptr @g, align 4
  ret void
}
define i32 @main() sanitize_thread {
  store i32 1, ptr @g, align 4
  call void @from_main()
  ret i32 0
}

;--- empty.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
@g = global i32 0, align 4
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr null, ptr null }]
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal void @from_main() {
  store i32 3, ptr @g, align 4
  ret void
}
define i32 @main() sanitize_thread {
  store i32 1, ptr @g, align 4
  call void @from_main()
  ret i32 0
}
