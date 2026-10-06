; The shared library-facts table (TsanLibFacts.def) tells STC that a function
; starts no thread. strverscmp is on neither TLI's list nor STC's own names,
; so only the table makes @calls_lib single-threaded. The twins differ in one
; thing each: @calls_misdeclared calls rawmemchr declared with three
; parameters where the table's row has two (the prototype check refuses it),
; and @calls_unknown calls a name the table does not have -- both still may
; create a thread.

; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s
; The table's off switch restores the old verdict: @calls_lib may create a thread.
; RUN: opt < %s -passes='print<single-threaded>' -disable-output -tsan-lib-facts=false 2>&1 | FileCheck %s --check-prefix=OFF

; CHECK-LABEL: Thread Creator Functions
; CHECK-NOT: calls_lib
; CHECK-DAG: calls_misdeclared
; CHECK-DAG: calls_unknown
; CHECK-LABEL: Multi-Threaded Functions
; CHECK-NOT: calls_lib
; CHECK-LABEL: Single-Threaded Functions
; CHECK: calls_lib
; CHECK-LABEL: Unclassified Functions
; OFF-LABEL: Thread Creator Functions
; OFF: calls_lib
; OFF-LABEL: Multi-Threaded Functions

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@a = internal global [8 x i8] zeroinitializer
@b = internal global [8 x i8] zeroinitializer

declare i32 @strverscmp(ptr, ptr)
declare i32 @strverscmq(ptr, ptr)

define internal i32 @calls_lib() {
  %r = call i32 @strverscmp(ptr @a, ptr @b)
  ret i32 %r
}

define internal i32 @calls_unknown() {
  %r = call i32 @strverscmq(ptr @a, ptr @b)
  ret i32 %r
}

define i32 @main() {
  %x = call i32 @calls_lib()
  %y = call i32 @calls_unknown()
  %z = call i32 @calls_misdeclared()
  ret i32 0
}

declare i32 @rawmemchr(ptr, i32, i32)

define internal i32 @calls_misdeclared() {
  %p = call i32 @rawmemchr(ptr @a, i32 0, i32 1)
  ret i32 %p
}
