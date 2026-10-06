; Under -tsan-whole-program the linked module is the whole program, so external
; linkage alone gives a function no unknown caller. Its address still does: a
; function whose address sits in a table's initializer (sqlite3_api_routines,
; the Redis module API), is stored into a slot at run time, or is passed to an
; external call can be called by code the analysis never sees, on any thread.
; Such a function is multi-threaded under WP, as without it. @direct_only is
; the twin: called only directly, in main's prefix, so WP makes it
; single-threaded, and the test can tell the two apart.

; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --check-prefix=OPEN
; RUN: opt < %s -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt 2>&1 | FileCheck %s --check-prefix=WP

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@table = global [1 x ptr] [ptr @in_table], align 8
@slot = global ptr null, align 8
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @qsort(ptr, i64, i64, ptr)

define void @in_table() {
  ret void
}

define void @stored() {
  ret void
}

define i32 @passed(ptr %x, ptr %y) {
  ret i32 0
}

define void @direct_only() {
  ret void
}

define internal ptr @worker(ptr %a) {
  ret ptr null
}

define i32 @main() {
  %t = alloca i64, align 8
  call void @direct_only()
  call void @in_table()
  call void @stored()
  store ptr @stored, ptr @slot, align 8
  call void @qsort(ptr null, i64 0, i64 8, ptr @passed)
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret i32 0
}

; OPEN-LABEL: Multi-Threaded Functions
; OPEN-DAG:   {{^  in_table$}}
; OPEN-DAG:   {{^  stored$}}
; OPEN-DAG:   {{^  passed$}}
; OPEN-DAG:   {{^  direct_only$}}
; OPEN-LABEL: Single-Threaded Functions

; WP-LABEL: Multi-Threaded Functions
; WP-DAG:   {{^  in_table$}}
; WP-DAG:   {{^  stored$}}
; WP-DAG:   {{^  passed$}}
; WP-LABEL: Single-Threaded Functions
; WP-DAG:   {{^  direct_only$}}
; WP-LABEL: Unclassified Functions
