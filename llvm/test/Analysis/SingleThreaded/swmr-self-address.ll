; Shape 42: head.next = &head writes the global and publishes its address in
; the same store. SWMR counted it as a plain write in main's single-threaded
; prefix, so @head was read-only while a thread wrote head.v through the loaded
; pointer. @head2 (positive twin) stores another global's address: it stays
; read-only.

; The printed order is not stable, so the positive and the negative are
; checked in separate runs.
; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --check-prefix=POS
; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --check-prefix=NEG

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

%struct.node = type { ptr, i32 }
@head = internal global %struct.node zeroinitializer, align 8
@head2 = internal global %struct.node zeroinitializer, align 8
@other = global i32 0, align 4

declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define internal ptr @w(ptr %a) nounwind {
  %n = load ptr, ptr @head, align 8
  %v = load i32, ptr getelementptr (%struct.node, ptr @head, i32 0, i32 1), align 8
  %n2 = load ptr, ptr @head2, align 8
  %v2 = load i32, ptr getelementptr (%struct.node, ptr @head2, i32 0, i32 1), align 8
  ret ptr null
}

define i32 @main() nounwind {
  store ptr @head, ptr @head, align 8
  store ptr @other, ptr @head2, align 8
  %t = alloca i64, align 8
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @w, ptr null)
  ret i32 0
}

; POS: Read-Only Globals
; POS: {{^  head2$}}

; NEG: Read-Only Globals
; NEG-NOT: {{^  head$}}
