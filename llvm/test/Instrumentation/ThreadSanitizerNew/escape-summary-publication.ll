; The publication rule defers to a whole-program summary that lists an
; argument as not escaping: the summary was computed from the callee's body
; under the same rule. Hand-written summaries (A29 findings 3 and 4):
; - cur/: written under this compiler's rules. @sink's fixed operand is
;   elided; @vsink's variadic operand still escapes although the summary lists
;   index 1 (a summary speaks for fixed parameters only).
; - old/: the same results with no rules line, as a compiler before the rule
;   wrote them. They are ignored, with a warning, and @sink's operand escapes:
;   a summary made before a call that sends what it reads published it would
;   vouch for exactly such arguments.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: opt < %t/b.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-use-analysis-summaries -tsan-summary-dir=%t/cur -tsan-summary-id=t1 -S 2>/dev/null | FileCheck %s --check-prefix=CUR
; RUN: opt < %t/b.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-use-analysis-summaries -tsan-summary-dir=%t/old -tsan-summary-id=t1 -S 2>/dev/null | FileCheck %s --check-prefix=OLD
; RUN: opt < %t/b.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-use-analysis-summaries -tsan-summary-dir=%t/old -tsan-summary-id=t1 -disable-output 2>&1 | FileCheck %s --check-prefix=WARN

; CUR-LABEL: @through_sink
; CUR-NOT:   call void @__tsan_write4(ptr %l)
; CUR:       ret void
; CUR-LABEL: @through_vsink_fixed
; CUR-NOT:   call void @__tsan_write4(ptr %l)
; CUR:       ret void
; CUR-LABEL: @through_vsink_variadic
; CUR:       call void @__tsan_write4(ptr %l)
; OLD-LABEL: @through_sink
; OLD:       call void @__tsan_write4(ptr %l)
; WARN:      warning: ignoring ea_summary.txt: written under rules '', this compile uses 'ea=2

;--- b.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
declare void @sink(ptr)
declare void @vsink(ptr, ...)
define void @through_sink() sanitize_thread {
  %l = alloca i32, align 4
  call void @sink(ptr %l)
  store i32 1, ptr %l, align 4
  ret void
}
define void @through_vsink_fixed() sanitize_thread {
  %l = alloca i32, align 4
  call void (ptr, ...) @vsink(ptr %l)
  store i32 1, ptr %l, align 4
  ret void
}
define void @through_vsink_variadic() sanitize_thread {
  %a = alloca i32, align 4
  %l = alloca i32, align 4
  call void (ptr, ...) @vsink(ptr %a, ptr %l)
  store i32 1, ptr %l, align 4
  ret void
}

;--- cur/ea_summary.txt
# tsan-summary-id: t1
# tsan-summary-flags: whole-program=1 external-symbols-md5=none
# tsan-summary-rules: ea=2 unknown-operand-is-top=1 integer-copies-escape=1 flow-insensitive=0 top-escapes-args=1 int-add-constant-only=1 contents-escape=1
sink: 0
vsink: 0 1

;--- old/ea_summary.txt
# tsan-summary-id: t1
# tsan-summary-flags: whole-program=1 external-symbols-md5=none
sink: 0
vsink: 0 1
