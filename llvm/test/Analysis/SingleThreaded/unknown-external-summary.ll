; A declaration the whole-program summary found single-threaded is thereby
; known not to start a thread. Unit a calls @helper, defined in unit b,
; before its own pthread_create. On its own, unit a must take @helper for a
; possible thread creator: main's single-threaded prefix ends there and
; @after_helper, called next, is multi-threaded. Seeded with the summary the
; linked program wrote, @helper is single-threaded, so the prefix survives
; and @after_helper with it.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: llvm-link -S %t/a.ll %t/b.ll -o %t/linked.ll
; RUN: opt < %t/linked.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=LINKED
; RUN: cat %t/sum/st_summary.txt | FileCheck %s --check-prefix=FILE
; RUN: opt < %t/a.ll -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --check-prefix=ALONE
; RUN: opt < %t/a.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=SEEDED

; LINKED-LABEL: Single-Threaded Functions
; LINKED-DAG: {{^}}  helper{{$}}
; LINKED-DAG: {{^}}  after_helper{{$}}
; FILE: --- Single-Threaded Functions ---
; FILE-NEXT: helper
; ALONE-LABEL: Multi-Threaded Functions
; ALONE: {{^}}  after_helper{{$}}
; ALONE-LABEL: Single-Threaded Functions
; ALONE-NOT: {{^}}  after_helper{{$}}
; ALONE-LABEL: Unclassified Functions
; SEEDED-LABEL: Multi-Threaded Functions
; SEEDED-NOT: {{^}}  after_helper{{$}}
; SEEDED-LABEL: Single-Threaded Functions
; SEEDED: {{^}}  after_helper{{$}}
; SEEDED-LABEL: Unclassified Functions

;--- a.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
@g = global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @helper()
define internal void @after_helper() {
  store i32 1, ptr @g, align 4
  ret void
}
define internal ptr @worker(ptr %a) {
  store i32 2, ptr @g, align 4
  ret ptr null
}
define i32 @main() {
  %t = alloca i64, align 8
  call void @helper()
  call void @after_helper()
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret i32 0
}

;--- b.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
@g = external global i32, align 4
define void @helper() {
  %v = load i32, ptr @g, align 4
  ret void
}
