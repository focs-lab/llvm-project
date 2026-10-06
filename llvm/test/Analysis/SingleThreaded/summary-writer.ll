; Only the whole-program pass writes analysis summaries, and it never reads
; one. A per-unit compile's verdicts rest on its own unit (its SWMR globals
; without the other units' writers, say); written where the next compile
; reads, they would seed it as if they covered the program.
;
; Per-unit compiles of the three analyses with summaries on write nothing
; (@locked is there so that lock ownership runs at all: it concludes nothing,
; and writes nothing, in a module without lock functions).
; The positive twin: the same analyses on the linked program with
; -tsan-whole-program write all three files. And a stale summary already in
; the whole-program pass's directory, under the same id, external-symbols
; digest and rules line (so that the old rule would have loaded it), is replaced rather than
; read: the pass sees the program entire, and @helper, which the stale file
; omits, is single-threaded in the new one.

; RUN: rm -rf %t && mkdir -p %t/unit %t/wp && split-file %s %t
; RUN: llvm-link -S %t/a.ll %t/b.ll -o %t/linked.ll
; RUN: opt < %t/a.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-summary-dir=%t/unit -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: opt < %t/a.ll -passes='print<lock-ownership>' -disable-output -tsan-use-analysis-summaries -tsan-summary-dir=%t/unit -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: opt < %t/a.ll -passes='print<escape-analysis-global>' -disable-output -tsan-use-analysis-summaries -tsan-summary-dir=%t/unit -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: ls %t/unit | count 0
; RUN: opt < %t/linked.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -tsan-summary-dir=%t/wp -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: opt < %t/linked.ll -passes='print<lock-ownership>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -tsan-summary-dir=%t/wp -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: opt < %t/linked.ll -passes='print<escape-analysis-global>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -tsan-summary-dir=%t/wp -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: ls %t/wp | FileCheck %s --check-prefix=WP
; RUN: opt < %t/linked.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%S/Inputs/no-external-symbols.txt -tsan-summary-dir=%t/stale -tsan-summary-id=t1 2>&1 > /dev/null
; RUN: cat %t/stale/st_summary.txt | FileCheck %s --check-prefix=STALE

; WP-DAG: ea_summary.txt
; WP-DAG: lo_summary.txt
; WP-DAG: st_summary.txt
; STALE: --- Single-Threaded Functions ---
; STALE-NEXT: helper

;--- a.ll
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"
@m = global [40 x i8] zeroinitializer, align 8
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
define void @locked() {
  %l = call i32 @pthread_mutex_lock(ptr @m)
  store i32 3, ptr @g, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  ret void
}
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

;--- stale/st_summary.txt
# tsan-summary-id: t1
# tsan-summary-flags: whole-program=1 external-symbols-md5=d41d8cd98f00b204e9800998ecf8427e
# tsan-summary-rules: ea=2 unknown-operand-is-top=1 integer-copies-escape=1 flow-insensitive=0 top-escapes-args=1 int-add-constant-only=1
--- Single-Threaded Functions ---
