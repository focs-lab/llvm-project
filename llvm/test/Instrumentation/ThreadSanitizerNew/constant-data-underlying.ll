; -tsan-constant-data-underlying: a read is skipped when every object its
; address is based on is a constant global, however the address is computed
; from them. Without the flag only one GEP instruction is stripped, so a read
; at a constant offset (a constant-expression GEP), through two GEPs, through
; a select of two tables or along a phi that walks a table is instrumented.
; A table of pointers is constant, but what its entries point to is not; a
; select between constant and mutable data may read the mutable one; a weak
; constant may be replaced by a mutable definition at link time.

; RUN: opt < %s -passes=tsan -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %s -passes=tsan -tsan-constant-data-underlying -S | FileCheck %s --check-prefixes=CHECK,ON

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%pair = type { i32, [4 x i32] }

@tbl = internal constant [4 x i32] [i32 1, i32 2, i32 3, i32 4], align 4
@tbl2 = internal constant [4 x i32] [i32 5, i32 6, i32 7, i32 8], align 4
@nested = internal constant %pair { i32 0, [4 x i32] [i32 1, i32 2, i32 3, i32 4] }, align 4
@mutable = global [4 x i32] zeroinitializer, align 4
@a = global i32 0, align 4
@ptrs = internal constant [1 x ptr] [ptr @a], align 8
@weak_tbl = weak constant [4 x i32] [i32 1, i32 2, i32 3, i32 4], align 4

; CHECK-LABEL: @constant_offset(
; OFF:           call void @__tsan_read4
; ON-NOT:        call void @__tsan_read4
; CHECK:         ret i32
define i32 @constant_offset() sanitize_thread {
  %v = load i32, ptr getelementptr inbounds (i8, ptr @tbl, i64 4), align 4
  ret i32 %v
}

; CHECK-LABEL: @two_geps(
; OFF:           call void @__tsan_read4
; ON-NOT:        call void @__tsan_read4
; CHECK:         ret i32
define i32 @two_geps(i64 %i) sanitize_thread {
  %arr = getelementptr inbounds %pair, ptr @nested, i64 0, i32 1
  %p = getelementptr inbounds [4 x i32], ptr %arr, i64 0, i64 %i
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

; CHECK-LABEL: @select_of_tables(
; OFF:           call void @__tsan_read4
; ON-NOT:        call void @__tsan_read4
; CHECK:         ret i32
define i32 @select_of_tables(i1 %c, i64 %i) sanitize_thread {
  %t = select i1 %c, ptr @tbl, ptr @tbl2
  %p = getelementptr inbounds [4 x i32], ptr %t, i64 0, i64 %i
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

; CHECK-LABEL: @walk_table(
; OFF:           call void @__tsan_read4
; ON-NOT:        call void @__tsan_read4
; CHECK:         ret i32
define i32 @walk_table(i64 %n) sanitize_thread {
entry:
  br label %loop
loop:
  %p = phi ptr [ @tbl, %entry ], [ %p.next, %loop ]
  %s = phi i32 [ 0, %entry ], [ %s.next, %loop ]
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr %p, align 4
  %s.next = add i32 %s, %v
  %p.next = getelementptr inbounds i32, ptr %p, i64 1
  %i.next = add i64 %i, 1
  %c = icmp ult i64 %i.next, %n
  br i1 %c, label %loop, label %exit
exit:
  ret i32 %s.next
}

; Negative: the entry of a constant table of pointers points to mutable data.
; CHECK-LABEL: @through_pointer_table(
; CHECK:         call void @__tsan_read4(ptr %p)
; CHECK:         ret i32
define i32 @through_pointer_table() sanitize_thread {
  %p = load ptr, ptr @ptrs, align 8
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

; Negative: one arm of the select is mutable.
; CHECK-LABEL: @select_with_mutable(
; CHECK:         call void @__tsan_read4
; CHECK:         ret i32
define i32 @select_with_mutable(i1 %c, i64 %i) sanitize_thread {
  %t = select i1 %c, ptr @tbl, ptr @mutable
  %p = getelementptr inbounds [4 x i32], ptr %t, i64 0, i64 %i
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

; Negative: a phi that may start from mutable data.
; CHECK-LABEL: @walk_either(
; CHECK:         call void @__tsan_read4
; CHECK:         ret i32
define i32 @walk_either(i1 %c, i64 %n) sanitize_thread {
entry:
  %start = select i1 %c, ptr @tbl, ptr @mutable
  br label %loop
loop:
  %p = phi ptr [ %start, %entry ], [ %p.next, %loop ]
  %s = phi i32 [ 0, %entry ], [ %s.next, %loop ]
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %v = load i32, ptr %p, align 4
  %s.next = add i32 %s, %v
  %p.next = getelementptr inbounds i32, ptr %p, i64 1
  %i.next = add i64 %i, 1
  %cc = icmp ult i64 %i.next, %n
  br i1 %cc, label %loop, label %exit
exit:
  ret i32 %s.next
}

; Negative: a weak constant, two GEPs deep.
; CHECK-LABEL: @weak_constant(
; CHECK:         call void @__tsan_read4
; CHECK:         ret i32
define i32 @weak_constant(i64 %i) sanitize_thread {
  %arr = getelementptr inbounds [4 x i32], ptr @weak_tbl, i64 0, i64 1
  %p = getelementptr inbounds i32, ptr %arr, i64 %i
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

; Negative: a store is never skipped by this rule, even one into constant
; data (undefined behaviour in the source, and a race TSan reports).
; CHECK-LABEL: @store_to_constant(
; CHECK:         call void @__tsan_write4
; CHECK:         ret void
define void @store_to_constant(i64 %i) sanitize_thread {
  %arr = getelementptr inbounds %pair, ptr @nested, i64 0, i32 1
  %p = getelementptr inbounds [4 x i32], ptr %arr, i64 0, i64 %i
  store i32 1, ptr %p, align 4
  ret void
}
