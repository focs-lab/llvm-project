; A whole-program run with -tsan-swmr-thread-roots writes its verdicts to
; st_summary.txt, and its rules line records the rule. A per-unit compile with
; the rule takes them; one without the rule ignores the summary, with a
; warning, so an arm "without the rule" that shares the summary directory
; cannot take its verdicts silently (audit A37, L3). The reverse holds too: a
; compile with the rule ignores a summary written without it. Under
; -tsan-summary-mismatch-fatal, as timed builds compile, either is an error
; (audit A37b), and so is a per-unit compile that finds no summary or has no
; id to read one under (audit A37c, C4); the whole-program run, which writes
; the summary, may find none.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/wp.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=s1 -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: FileCheck %s --check-prefix=SUM < %t/sum/st_summary.txt
; RUN: opt < %t/unit.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=s1 -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: opt < %t/unit.ll -passes='print<single-threaded>' -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=s1 -disable-output 2>&1 | FileCheck %s --check-prefixes=WARN,NO
; RUN: opt < %t/wp.ll -passes='print<single-threaded>' -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum0 -tsan-summary-id=s1 -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/unit.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum0 -tsan-summary-id=s1 -disable-output 2>&1 | FileCheck %s --check-prefixes=WARN,NO
; RUN: not opt < %t/unit.ll -passes='print<single-threaded>' -tsan-use-analysis-summaries -tsan-summary-mismatch-fatal -tsan-summary-dir=%t/sum -tsan-summary-id=s1 -disable-output 2>&1 | FileCheck %s --check-prefix=FATAL
; RUN: not opt < %t/unit.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-use-analysis-summaries -tsan-summary-mismatch-fatal -tsan-summary-dir=%t/nowhere -tsan-summary-id=s1 -disable-output 2>&1 | FileCheck %s --check-prefix=MISSING
; RUN: not opt < %t/unit.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-use-analysis-summaries -tsan-summary-mismatch-fatal -tsan-summary-dir=%t/sum -disable-output 2>&1 | FileCheck %s --check-prefix=NOID
; RUN: opt < %t/wp.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-use-analysis-summaries -tsan-summary-mismatch-fatal -tsan-summary-dir=%t/sum2 -tsan-summary-id=s2 -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: FileCheck %s --check-prefix=SUM < %t/sum2/st_summary.txt
; FATAL:   tsan summary: st_summary.txt: written under rules
; MISSING: tsan summary: st_summary.txt: not found in {{.*}}nowhere
; NOID:    tsan summary: no -tsan-summary-id to read st_summary.txt under

; SUM:     # tsan-summary-rules: {{.*}} swmr-thread-roots=2
; SUM:     {{^g$}}
; WARN:    warning: ignoring st_summary.txt: written under rules
; RO:      Read-Only Globals
; RO:      {{^  g$}}
; NO:      Read-Only Globals
; NO-NOT:  {{^  g$}}

;--- ext.txt
# tsan-external-symbols v1

;--- wp.ll
@g = global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- unit.ll
@g = external global i32
define i32 @get_g() {
  %v = load i32, ptr @g
  ret i32 %v
}
