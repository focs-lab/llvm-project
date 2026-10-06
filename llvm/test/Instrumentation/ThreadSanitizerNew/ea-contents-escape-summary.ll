; -tsan-ea-contents-escape across the summary file: the whole-program pass
; writes ea_summary.txt with the flag in its rules line; an argument whose
; escape is CONTENTS alone is not listed as non-escaping (a per-unit reader
; cannot represent CONTENTS), so the per-unit caller keeps its check. Twin: an
; external function that publishes nothing is listed, and its caller's check
; goes.

; RUN: rm -rf %t && mkdir -p %t/sum %t/cwd && split-file %s %t && cd %t/cwd
; RUN: echo "# tsan-external-symbols v1" > %t/ext.txt
; RUN: opt < %t/lib.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -disable-output
; RUN: FileCheck %s --check-prefix=SUM < %t/sum/ea_summary.txt
; RUN: opt < %t/caller.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=UNIT

; SUM:     # tsan-summary-rules: {{.*}} contents-escape=1
; SUM-NOT: leaf_ext:
; SUM:     quiet_ext: 0
; SUM-NOT: leaf_ext:

; UNIT-LABEL: define void @use_leaf(
; UNIT:       call void @__tsan_write8(ptr %tokens)
; UNIT-LABEL: define void @use_quiet(
; UNIT-NOT:   call void @__tsan_write8(ptr %tokens)
; UNIT:       ret void

;--- lib.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
declare void @publish(ptr)
define void @leaf_ext(ptr %slot) sanitize_thread {
  %v = load ptr, ptr %slot, align 8
  call void @publish(ptr %v)
  ret void
}
define void @quiet_ext(ptr %slot) sanitize_thread {
  %v = load ptr, ptr %slot, align 8
  ret void
}
define i32 @main() sanitize_thread {
  %t = alloca [4 x ptr], align 16
  call void @leaf_ext(ptr %t)
  call void @quiet_ext(ptr %t)
  ret i32 0
}

;--- caller.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
declare void @leaf_ext(ptr)
declare void @quiet_ext(ptr)
define void @use_leaf(ptr %buf) sanitize_thread {
  %tokens = alloca [4 x ptr], align 16
  call void @leaf_ext(ptr %tokens)
  store ptr %buf, ptr %tokens, align 16
  ret void
}
define void @use_quiet(ptr %buf) sanitize_thread {
  %tokens = alloca [4 x ptr], align 16
  call void @quiet_ext(ptr %tokens)
  store ptr %buf, ptr %tokens, align 16
  ret void
}
