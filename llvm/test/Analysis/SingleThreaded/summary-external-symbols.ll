; A summary records the external-symbols list it was made with, by an MD5 of the
; list's sorted names (the same names in another order are the same list). A
; rerun of the whole-program pass into the same directory with a new list
; rewrites the summary rather than loading it, so it cannot keep results the
; new list forbids (audit A13's H3, A11's S2). A compile that has a list still
; does not load a summary made with another one (OTHER); a compile without a
; list, a per-unit build reading the summaries, loads it as before.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%t/a.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=WRITE --implicit-check-not=warning
; RUN: FileCheck %s --check-prefix=FILE < %t/sum/st_summary.txt
; RUN: opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%t/a.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=SAME --implicit-check-not=warning
; RUN: opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%t/a-reordered.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=SAME --implicit-check-not=warning
; RUN: opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=CONSUMER --implicit-check-not=warning
; RUN: opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%t/b.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=SAME --implicit-check-not=warning
; RUN: FileCheck %s --check-prefix=FILEB < %t/sum/st_summary.txt
; RUN: opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-external-symbols=%t/a.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 2>&1 | FileCheck %s --check-prefix=OTHER

; WRITE: Single-Threaded Functions
; FILE: # tsan-summary-id: t1
; FILE-NEXT: # tsan-summary-flags: whole-program=1 external-symbols={{.*}}a.txt external-symbols-md5={{[0-9a-f]{32}$}}
; FILEB: # tsan-summary-id: t1
; FILEB-NEXT: # tsan-summary-flags: whole-program=1 external-symbols={{.*}}b.txt external-symbols-md5={{[0-9a-f]{32}$}}
; SAME: Single-Threaded Functions
; CONSUMER: Single-Threaded Functions
; OTHER: warning: ignoring st_summary.txt: written with another -tsan-external-symbols list

;--- a.txt
# tsan-external-symbols v1
exported_fn
other_fn

;--- a-reordered.txt
# tsan-external-symbols v1
other_fn
exported_fn

;--- b.txt
# tsan-external-symbols v1
exported_fn

;--- m.ll
declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define void @exported_fn() {
  ret void
}

define void @other_fn() {
  ret void
}

define internal ptr @worker(ptr %a) {
  call void @other_fn()
  ret ptr null
}

define i32 @main() {
  %t = alloca i64, align 8
  call void @exported_fn()
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret i32 0
}
