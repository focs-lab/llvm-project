; Analysis summaries are on by default: a per-unit compile that names the
; summary directory and id reads the summary without
; -tsan-use-analysis-summaries, and =false still turns it off. The build's
; summary is the one the linked program wrote under id t1: with it @helper is
; single-threaded and so is @after_helper after it; without it, @helper may
; create a thread and @after_helper is multi-threaded.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: llvm-link -S %t/a.ll %t/b.ll -o %t/linked.ll
; RUN: opt < %t/linked.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: opt < %t/a.ll -passes='print<single-threaded>' -disable-output -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=DEFAULT
; RUN: opt < %t/a.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries=false -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=OFF

; DEFAULT-LABEL: Multi-Threaded Functions
; DEFAULT-NOT: {{^}}  after_helper{{$}}
; DEFAULT-LABEL: Single-Threaded Functions
; DEFAULT: {{^}}  after_helper{{$}}
; DEFAULT-LABEL: Unclassified Functions
; OFF-LABEL: Multi-Threaded Functions
; OFF: {{^}}  after_helper{{$}}
; OFF-LABEL: Single-Threaded Functions
; OFF-NOT: {{^}}  after_helper{{$}}
; OFF-LABEL: Unclassified Functions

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
