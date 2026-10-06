; -tsan-de-verified-wide: the inline hit test is exact at any site, so an
; access dominance does not cover gets it too where its location was likely
; checked earlier in the same epoch: on most paths (partial availability), or
; around a loop. Each case has a twin that differs in one thing and keeps its
; plain call. The census prints each site's class and estimated probability
; and changes nothing.

; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-de-verified-wide -S | FileCheck %s --check-prefix=WIDE
; A frequency floor of 2 (the block runs at least twice per entry, by the static estimate) keeps the test in @lc's
; loop and takes it from @pa's join, which runs once per call.
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-de-verified-wide -tsan-de-verified-wide-min-freq=2.0 -S | FileCheck %s --check-prefix=FLOOR
; Loops only: @lc's loop keeps the test, @pa's join, in no loop, loses it.
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-de-verified-wide -tsan-de-verified-wide-loops-only -S | FileCheck %s --check-prefix=LOOPS
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -S | FileCheck %s --check-prefix=VER
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-de-verified-wide-census -disable-output 2>&1 | FileCheck %s --check-prefix=CENSUS
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-de-verified-wide-census -S 2>/dev/null | FileCheck %s --check-prefix=VER
; A site given the test stays out of the loop guard, as DE's verified sites do.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-de-verified-wide -tsan-loop-guard -S | FileCheck %s --check-prefix=WIDE-LG
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-loop-guard -S | FileCheck %s --check-prefix=LG

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
declare void @opaque()

; Checked on the likely path (90 %): the store after the join is tested.
; Without the flag (and under the census) it keeps its call.
define void @pa(i1 %c) sanitize_thread {
; WIDE-LABEL: define void @pa(
; WIDE:       then:
; WIDE-NEXT:    call void @__tsan_write4(ptr @x)
; WIDE-NEXT:    store i32 1, ptr @x
; WIDE:       join:
; WIDE-NOT:     call void @__tsan_write4(ptr @x)
; WIDE:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; WIDE:         store i32 2, ptr @x
; VER-LABEL: define void @pa(
; VER:       join:
; VER-NEXT:    call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 2, ptr @x
; FLOOR-LABEL: define void @pa(
; FLOOR:       join:
; FLOOR-NEXT:    call void @__tsan_write4(ptr @x)
; FLOOR-NEXT:    store i32 2, ptr @x
; LOOPS-LABEL: define void @pa(
; LOOPS:       join:
; LOOPS-NEXT:    call void @__tsan_write4(ptr @x)
; LOOPS-NEXT:    store i32 2, ptr @x
entry:
  br i1 %c, label %then, label %join, !prof !0
then:
  store i32 1, ptr @x, align 4
  br label %join
join:
  store i32 2, ptr @x, align 4
  ret void
}

; Twin: the checked path is the unlikely one (10 %).
define void @pa_unlikely(i1 %c) sanitize_thread {
; WIDE-LABEL: define void @pa_unlikely(
; WIDE-NOT:     _miss2
; WIDE:       join:
; WIDE-NEXT:    call void @__tsan_write4(ptr @x)
; WIDE-NEXT:    store i32 2, ptr @x
entry:
  br i1 %c, label %then, label %join, !prof !1
then:
  store i32 1, ptr @x, align 4
  br label %join
join:
  store i32 2, ptr @x, align 4
  ret void
}

; Twin: a call that may release follows the check on the likely path.
define void @pa_release(i1 %c) sanitize_thread {
; WIDE-LABEL: define void @pa_release(
; WIDE-NOT:     _miss2
; WIDE:       join:
; WIDE-NEXT:    call void @__tsan_write4(ptr @x)
; WIDE-NEXT:    store i32 2, ptr @x
entry:
  br i1 %c, label %then, label %join, !prof !0
then:
  store i32 1, ptr @x, align 4
  call void @opaque()
  br label %join
join:
  store i32 2, ptr @x, align 4
  ret void
}

; Checked on most paths, but the store after the join does not post-dominate
; the one in %then: the census's PA class (in @pa it is RPD).
define void @pa_exit(i1 %c, i1 %d) sanitize_thread {
entry:
  br i1 %c, label %then, label %join, !prof !0
then:
  store i32 1, ptr @x, align 4
  br i1 %d, label %out, label %join, !prof !2
out:
  ret void
join:
  store i32 2, ptr @x, align 4
  ret void
}

; The same address in every iteration and nothing that may release: every
; iteration after the first hits.
define void @lc(i32 %n) sanitize_thread {
; WIDE-LABEL: define void @lc(
; WIDE:       loop:
; WIDE-NOT:     call void @__tsan_write4(ptr @x)
; WIDE:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; WIDE:         store i32 %i, ptr @x
; VER-LABEL: define void @lc(
; VER:       loop:
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 %i, ptr @x
; FLOOR-LABEL: define void @lc(
; FLOOR:       loop:
; FLOOR-NOT:     call void @__tsan_write4(ptr @x)
; FLOOR:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; FLOOR:         store i32 %i, ptr @x
; LOOPS-LABEL: define void @lc(
; LOOPS:       loop:
; LOOPS-NOT:     call void @__tsan_write4(ptr @x)
; LOOPS:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; LOOPS:         store i32 %i, ptr @x
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr @x, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; WIDE-LG-LABEL: define void @lc(
; WIDE-LG-NOT:     tsan.lg.gen
; WIDE-LG:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; LG-LABEL: define void @lc(
; LG:         %tsan.lg.gen{{[0-9]*}} = load atomic volatile i64, ptr @__tsan_shadow_generation
; LG-NOT:     _miss2
; LG:         ret void

; Twin of @lc: the pointer is defined in the loop, a new address in every
; iteration, so nothing checked in one iteration helps the next.
define void @array_loop(ptr %a, i64 %n) sanitize_thread {
; WIDE-LABEL: define void @array_loop(
; WIDE-NOT:     _miss2
; WIDE:         call void @__tsan_write4(ptr %p)
; WIDE-NEXT:    store i32 0, ptr %p
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %i.next = add i64 %i, 1
  %done = icmp eq i64 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; The threshold: checked on 51 % of the paths gets the test, on 49 % not.
define void @pa_51(i1 %c) sanitize_thread {
; WIDE-LABEL: define void @pa_51(
; WIDE:       join:
; WIDE-NOT:     call void @__tsan_write4(ptr @x)
; WIDE:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
entry:
  br i1 %c, label %then, label %join, !prof !3
then:
  store i32 1, ptr @x, align 4
  br label %join
join:
  store i32 2, ptr @x, align 4
  ret void
}

define void @pa_49(i1 %c) sanitize_thread {
; WIDE-LABEL: define void @pa_49(
; WIDE-NOT:     _miss2
; WIDE:       join:
; WIDE-NEXT:    call void @__tsan_write4(ptr @x)
entry:
  br i1 %c, label %then, label %join, !prof !4
then:
  store i32 1, ptr @x, align 4
  br label %join
join:
  store i32 2, ptr @x, align 4
  ret void
}

; Twin: a call in the loop that may release.
define void @lc_call(i32 %n) sanitize_thread {
; WIDE-LABEL: define void @lc_call(
; WIDE-NOT:     _miss2
; WIDE:       loop:
; WIDE:         call void @__tsan_write4(ptr @x)
; WIDE-NEXT:    store i32 %i, ptr @x
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr @x, align 4
  call void @opaque()
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; Dominance covers the second store: DOM, as without the flag.
define void @dom() sanitize_thread {
entry:
  store i32 1, ptr @x, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; A read is satisfied by a write's record; a write is not by a read's.
define void @kinds(i1 %c) sanitize_thread {
; WIDE-LABEL: define void @kinds(
; WIDE:       join:
; WIDE:         call void @__tsan_read4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; WIDE:         %v = load i32, ptr @x
; WIDE:       join2:
; WIDE-NEXT:    call void @__tsan_write4(ptr @x)
; WIDE-NEXT:    store i32 %v, ptr @x
entry:
  br i1 %c, label %then, label %join, !prof !0
then:
  store i32 1, ptr @x, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  call void @opaque()
  br i1 %c, label %then2, label %join2, !prof !0
then2:
  %w = load i32, ptr @x, align 4
  br label %join2
join2:
  store i32 %v, ptr @x, align 4
  ret void
}

; CENSUS-DAG: TSAN-WIDE NONE 0.000 pa 0
; CENSUS-DAG: TSAN-WIDE RPD 0.{{[5-9][0-9]*}} pa 0 1.000 0{{$}}
; CENSUS-DAG: TSAN-WIDE RPD 0.{{[0-4][0-9]*}} pa_unlikely 0
; CENSUS-DAG: TSAN-WIDE NONE 0.000 pa_release 0
; CENSUS-DAG: TSAN-WIDE PA 0.{{[5-9][0-9]*}} pa_exit 0
; CENSUS-DAG: TSAN-WIDE LC 0.{{[5-9][0-9]*}} lc 0 {{([2-9]|[1-9][0-9]+)\.[0-9][0-9][0-9]}} 1{{$}}
; CENSUS-DAG: TSAN-WIDE NONE 0.000 lc_call 0
; CENSUS-DAG: TSAN-WIDE DOM 1.000 dom 0
; CENSUS-DAG: TSAN-WIDE NONE 0.000 array_loop 0
; CENSUS-DAG: TSAN-WIDE RPD 0.510 pa_51 0
; CENSUS-DAG: TSAN-WIDE RPD 0.490 pa_49 0

!0 = !{!"branch_weights", i32 90, i32 10}
!1 = !{!"branch_weights", i32 10, i32 90}
!2 = !{!"branch_weights", i32 1, i32 99}
!3 = !{!"branch_weights", i32 51, i32 49}
!4 = !{!"branch_weights", i32 49, i32 51}
