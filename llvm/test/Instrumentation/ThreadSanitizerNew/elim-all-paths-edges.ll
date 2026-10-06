; -tsan-de-all-paths, the edges of the dataflow (audit A41, missing tests 1-9). Each case that must stay checked has
; a twin, differing in one thing, where the join is covered; the DOM prefix shows that dominance alone covers none
; of them, so a covered join is the dataflow's. Prefixes: APD for removal mode, VOL with -tsan-distinguish-volatile,
; PD for dominance and post-dominance (the post-dominance gate). Statistics need an assertions build.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-all-paths -S | FileCheck %s --check-prefix=APD
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefix=DOM
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-all-paths -tsan-distinguish-volatile -S | FileCheck %s --check-prefix=VOL
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -tsan-de-all-paths -S | FileCheck %s --check-prefix=PD
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -tsan-de-all-paths -stats -disable-output 2>&1 | FileCheck %s --check-prefix=STATS
; REQUIRES: asserts

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@y = global i32 0, align 4
@w = global i64 0, align 8
@vt = global [2 x ptr] zeroinitializer, align 8

declare void @opaque()
declare i32 @pthread_mutex_unlock(ptr) nounwind
@m = global [40 x i8] zeroinitializer, align 8
declare i32 @__gxx_personality_v0(...)

; Defined, returns, touches nothing: the sync-free summaries call it free of synchronization.
define internal void @quiet() {
  ret void
}

; 1. Unwind edge. Each arm checks @x, then invokes an unknown callee: the landing pad's read follows a call that may
; release on every path, and stays.
define void @unwind_unknown(i1 %c) sanitize_thread personality ptr @__gxx_personality_v0 {
; APD-LABEL: define void @unwind_unknown(
; APD:       lpad:
; APD:         call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  invoke void @opaque() to label %done unwind label %lpad
b:
  store i32 2, ptr @x, align 4
  invoke void @opaque() to label %done unwind label %lpad
done:
  ret void
lpad:
  %lp = landingpad { ptr, i32 } cleanup
  %v = load i32, ptr @x, align 4
  resume { ptr, i32 } %lp
}

; Twin: the callee is sync-free, so the check before it holds on the unwind edge too.
define void @unwind_syncfree(i1 %c) sanitize_thread personality ptr @__gxx_personality_v0 {
; APD-LABEL: define void @unwind_syncfree(
; APD:       lpad:
; APD-NOT:     call void @__tsan_read4
; APD:         %v = load i32, ptr @x
; DOM-LABEL: define void @unwind_syncfree(
; DOM:       lpad:
; DOM:         call void @__tsan_read4(ptr @x)
; DOM-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  invoke void @quiet() to label %done unwind label %lpad
b:
  store i32 2, ptr @x, align 4
  invoke void @quiet() to label %done unwind label %lpad
done:
  ret void
lpad:
  %lp = landingpad { ptr, i32 } cleanup
  %v = load i32, ptr @x, align 4
  resume { ptr, i32 } %lp
}

; 2. A cycle with two entries, irreducible, @x read on one entry only. Every path into %la has read @x (on its
; entry or in %lb), so %la's read is covered; %lb is entered from %pb without a check, and its read stays.
define void @two_entry_cycle(i1 %c, i1 %d) sanitize_thread {
; APD-LABEL: define void @two_entry_cycle(
; APD:       la:
; APD-NOT:     call void @__tsan_read4
; APD:         %v = load i32, ptr @x
; APD:       lb:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %w = load i32, ptr @x
; DOM-LABEL: define void @two_entry_cycle(
; DOM:       la:
; DOM-NEXT:    call void @__tsan_read4(ptr @x)
; DOM-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %pa, label %pb
pa:
  %u = load i32, ptr @x, align 4
  br label %la
pb:
  br label %lb
la:
  %v = load i32, ptr @x, align 4
  br i1 %d, label %lb, label %exit
lb:
  %w = load i32, ptr @x, align 4
  br i1 %d, label %la, label %exit
exit:
  ret void
}

; 3. Mixed arms (A41, L3, pinned as it is): a write on one arm and a read on the other cover nothing at the join,
; not even a read; nor do an 8-byte and a 4-byte write cover a 4-byte read. Both would be sound to cover; the
; dataflow generates only each check's own fact.
define i32 @mixed_kinds(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @mixed_kinds(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  %r = load i32, ptr @x, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

define i32 @mixed_widths(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @mixed_widths(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @w)
; APD-NEXT:    %v = load i32, ptr @w
entry:
  br i1 %c, label %a, label %b
a:
  store i64 1, ptr @w, align 8
  br label %join
b:
  store i32 2, ptr @w, align 8
  br label %join
join:
  %v = load i32, ptr @w, align 8
  ret i32 %v
}

; 4. An arm that synchronizes after its check: a seq_cst atomic store, a fence, an indirect call. The join stays.
define i32 @arm_atomic(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @arm_atomic(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4
  store atomic i32 1, ptr @y seq_cst, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

define i32 @arm_fence(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @arm_fence(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4
  fence seq_cst
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

define i32 @arm_indirect(i1 %c, ptr %fp) sanitize_thread {
; APD-LABEL: define i32 @arm_indirect(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4
  call void %fp() nounwind
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; Twin of the three: the arm with a sync-free call after its check; covered.
define i32 @arm_syncfree(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @arm_syncfree(
; APD:       join:
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4
  call void @quiet()
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; 5. A base that is a load in a loop header: each iteration's %p is a new instance. The latch writes this
; iteration's %p; the next iteration's read is of another address, and stays. (Nothing kills the latch's fact at
; the header: the entry edge brings no fact about %p, and the meet is an intersection; the pass asserts it.)
define void @loaded_base(ptr %pp, i32 %n) sanitize_thread {
; APD-LABEL: define void @loaded_base(
; APD:       header:
; APD:         call void @__tsan_read4(ptr %p)
; APD-NEXT:    %v = load i32, ptr %p
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  %p = load ptr, ptr %pp, align 8
  %v = load i32, ptr %p, align 4
  br label %latch
latch:
  store i32 %i, ptr %p, align 4
  %inc = add i32 %i, 1
  %more = icmp slt i32 %inc, %n
  br i1 %more, label %header, label %exit
exit:
  ret void
}

; 6. Checks that cover nothing. An 8-byte write that is not provably aligned may straddle two granules.
define i64 @two_granule_arms(i1 %c) sanitize_thread {
; APD-LABEL: define i64 @two_granule_arms(
; APD:       join:
; APD-NEXT:    call void @__tsan_read8(ptr @w)
; APD-NEXT:    %v = load i64, ptr @w
entry:
  br i1 %c, label %a, label %b
a:
  store i64 1, ptr @w, align 1
  br label %join
b:
  store i64 2, ptr @w, align 1
  br label %join
join:
  %v = load i64, ptr @w, align 8
  ret i64 %v
}

; Volatile arms cover the join without -tsan-distinguish-volatile (the twin), and not with it: the two then emit
; different runtime calls.
define i32 @volatile_arms(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @volatile_arms(
; APD:       join:
; APD-NEXT:    %v = load i32, ptr @x
; VOL-LABEL: define i32 @volatile_arms(
; VOL:       join:
; VOL-NEXT:    call void @__tsan_read4(ptr @x)
; VOL-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store volatile i32 1, ptr @x, align 4
  br label %join
b:
  store volatile i32 2, ptr @x, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; A vtable-pointer store may check nothing (the runtime checks it only when the value changes).
define ptr @vptr_arms(i1 %c, ptr %obj) sanitize_thread {
; APD-LABEL: define ptr @vptr_arms(
; APD:       join:
; APD-NEXT:    call void @__tsan_read8(ptr %obj)
; APD-NEXT:    %v = load ptr, ptr %obj
entry:
  br i1 %c, label %a, label %b
a:
  store ptr @vt, ptr %obj, align 8, !tbaa !0
  br label %join
b:
  store ptr @vt, ptr %obj, align 8, !tbaa !0
  br label %join
join:
  %v = load ptr, ptr %obj, align 8
  ret ptr %v
}

; A scalable-vector store has no fixed extent: it covers nothing (and must not crash the dataflow).
define i32 @scalable_arms(i1 %c, ptr %p, <vscale x 4 x i32> %v) sanitize_thread {
; APD-LABEL: define i32 @scalable_arms(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr %p)
; APD-NEXT:    %r = load i32, ptr %p
entry:
  br i1 %c, label %a, label %b
a:
  store <vscale x 4 x i32> %v, ptr %p, align 4
  br label %join
b:
  store <vscale x 4 x i32> %v, ptr %p, align 4
  br label %join
join:
  %r = load i32, ptr %p, align 4
  ret i32 %r
}

; 7. An arm whose access gets no check (!nosanitize): that path reaches the join unchecked.
define i32 @unchecked_arm(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @unchecked_arm(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4, !nosanitize !3
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; 8. The post-dominance gate. Dominance removes the write on %a for the entry's; the release on %b keeps dominance
; from the entry's write to the join's, but not post-dominance, which then removes the entry's check for the join's,
; a later check. At %a nothing is checked yet, and its removed write must generate nothing. The outcome cannot show
; it here (the join is checked, and the path through %b has a release before it), so the statistic does: one
; removed access withheld.
define void @postdom_gate(i1 %c) sanitize_thread {
; PD-LABEL: define void @postdom_gate(
; PD:       entry:
; PD-NOT:     call void @__tsan_write4
; PD:         store i32 1, ptr @x
; PD:       a:
; PD-NEXT:    store i32 2, ptr @x
; PD:       join:
; PD-NEXT:    call void @__tsan_write4_keep(ptr @x)
; PD-NEXT:    store i32 3, ptr @x
entry:
  store i32 1, ptr @x, align 4
  br i1 %c, label %a, label %b
a:
  store i32 2, ptr @x, align 4
  br label %join
b:
  %r = call i32 @pthread_mutex_unlock(ptr @m)
  br label %join
join:
  store i32 3, ptr @x, align 4
  ret void
}
; STATS: 1 tsan - Number of removed accesses withheld from the all-paths facts because post-dominance removed their cover

; 9. A chain. %g1 and %g2 are one address that alias analysis proves and the dataflow's base-and-offset does not.
; On %a, dominance removes the write through %g2 for the one through %g1; that removed write then generates the %g2
; fact the join needs, while %g1's own fact does not match the join's address. Covered, and the root and the other
; arm's write keep their records.
define i32 @chain(i1 %c, ptr %base, i64 %k) sanitize_thread {
; APD-LABEL: define i32 @chain(
; APD:       a:
; APD-NEXT:    call void @__tsan_write4_keep(ptr %g1)
; APD-NEXT:    store i32 1, ptr %g1
; APD-NEXT:    store i32 2, ptr %g2
; APD:       b:
; APD-NEXT:    call void @__tsan_write4_keep(ptr %g2)
; APD-NEXT:    store i32 3, ptr %g2
; APD:       join:
; APD-NEXT:    %v = load i32, ptr %g2
; DOM-LABEL: define i32 @chain(
; DOM:       join:
; DOM-NEXT:    call void @__tsan_read4(ptr %g2)
; DOM-NEXT:    %v = load i32, ptr %g2
entry:
  %g1 = getelementptr inbounds i8, ptr %base, i64 %k
  %g2 = getelementptr inbounds i8, ptr %base, i64 %k
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr %g1, align 4
  store i32 2, ptr %g2, align 4
  br label %join
b:
  store i32 3, ptr %g2, align 4
  br label %join
join:
  %v = load i32, ptr %g2, align 4
  ret i32 %v
}

; Twin: without the removed write on %a, the %g1 fact alone does not match, and the join stays.
define i32 @chain_without_link(i1 %c, ptr %base, i64 %k) sanitize_thread {
; APD-LABEL: define i32 @chain_without_link(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr %g2)
; APD-NEXT:    %v = load i32, ptr %g2
entry:
  %g1 = getelementptr inbounds i8, ptr %base, i64 %k
  %g2 = getelementptr inbounds i8, ptr %base, i64 %k
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr %g1, align 4
  br label %join
b:
  store i32 3, ptr %g2, align 4
  br label %join
join:
  %v = load i32, ptr %g2, align 4
  ret i32 %v
}

!0 = !{!1, !1, i64 0}
!1 = !{!"vtable pointer", !2, i64 0}
!2 = !{!"Simple C++ TBAA"}
!3 = !{}
