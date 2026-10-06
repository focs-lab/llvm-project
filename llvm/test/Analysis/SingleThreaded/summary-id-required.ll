; A summary is read only under a non-empty -tsan-summary-id, the one it was
; written under. The summary directory is relative to the working directory
; by default, so without an id a summary another build left there would be
; taken as this build's.
;
; Without an id: the linked program writes a summary with no id, and unit a,
; compiled with no id either, does not read it: @helper stays a possible thread
; creator, main's single-threaded prefix ends at the call, and @after_helper
; is multi-threaded (the unit on its own). The positive twin: the same with
; id t1 on both sides, and @after_helper is single-threaded.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: llvm-link -S %t/a.ll %t/b.ll -o %t/linked.ll
; RUN: opt < %t/linked.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -tsan-summary-dir=%t/noid 2>&1 > /dev/null
; RUN: opt < %t/a.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-summary-dir=%t/noid 2>&1 | FileCheck %s --check-prefix=NOID
; RUN: opt < %t/linked.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -tsan-summary-dir=%t/id -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: opt < %t/a.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-summary-dir=%t/id -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=ID

; NOID-LABEL: Multi-Threaded Functions
; NOID: {{^}}  after_helper{{$}}
; NOID-LABEL: Single-Threaded Functions
; NOID-NOT: {{^}}  after_helper{{$}}
; NOID-LABEL: Unclassified Functions
; ID-LABEL: Multi-Threaded Functions
; ID-NOT: {{^}}  after_helper{{$}}
; ID-LABEL: Single-Threaded Functions
; ID: {{^}}  after_helper{{$}}
; ID-LABEL: Unclassified Functions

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
