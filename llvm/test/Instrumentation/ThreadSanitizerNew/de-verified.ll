; -tsan-de-verified: an access dominance covers keeps its check, as the
; runtime's own fast-path hit test inline, calling the runtime only on a miss.
; The cover keeps its call. Post-dominance, merging and loop ranges are off
; under the flag: their covered accesses could not be verified so. Each
; verified RUN has the same flags without -tsan-de-verified as its control.

; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -S | FileCheck %s --check-prefix=VER
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefix=DOM
; RUN: opt < %s -passes=tsan -tsan-de-verified -S | FileCheck %s --check-prefix=NODE
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-postdom -S | FileCheck %s --check-prefix=PD
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-postdom -tsan-de-verified -S | FileCheck %s --check-prefix=PD-VER
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-merge -S | FileCheck %s --check-prefix=MERGE
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-merge -tsan-de-verified -S | FileCheck %s --check-prefix=MERGE-VER
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-loop-ranges -S | FileCheck %s --check-prefix=RANGES
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-loop-ranges -tsan-de-verified -S | FileCheck %s --check-prefix=RANGES-VER
; Verified sites stay out of the loop guard and out of batches; covered
; accesses the test cannot take keep the plain call; on another target there
; is no test at all.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-loop-guard -S | FileCheck %s --check-prefix=LG
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-batch-checks -S | FileCheck %s --check-prefix=BATCH
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-compound-read-before-write -S | FileCheck %s --check-prefix=COMPOUND
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -mtriple=aarch64-unknown-linux-gnu -S | FileCheck %s --check-prefix=AARCH64
; A pass after instrumentation (as in LTO) must not reuse one test's shadow
; cells for the next: each test reads them afresh.
; RUN: opt < %s -passes='tsan,gvn' -tsan-use-dominance-analysis-dom -tsan-de-verified -S | FileCheck %s --check-prefix=GVN

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@s = global [2 x i32] zeroinitializer, align 8
@y = global i32 0, align 4
@z = global i32 0, align 4
@u = global i32 0, align 4
@v16 = global <4 x i32> zeroinitializer, align 16

; Dominance covers the second store. Verified: the first store keeps its call,
; the second gets the hit test and the miss call. Dominance alone drops it.
; Without dominance the flag changes nothing.
define void @two_stores() sanitize_thread {
; VER-LABEL: define void @two_stores(
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 1, ptr @x
; VER:         %tsan.thr{{[0-9]*}} = load ptr
; VER:         %tsan.cells{{[0-9]*}} = load volatile <4 x i32>
; VER:         br i1 %{{.*}}, !prof
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x, ptr %tsan.shadow{{[0-9]*}}, i32 %{{.*}})
; VER-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
; VER:         store i32 2, ptr @x
; DOM-LABEL: define void @two_stores(
; DOM:         call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:    store i32 1, ptr @x
; DOM-NEXT:    store i32 2, ptr @x
; NODE-LABEL: define void @two_stores(
; NODE-NOT:     %tsan.thr
; NODE:         call void @__tsan_write4(ptr @x)
; NODE-NEXT:    store i32 1, ptr @x
; NODE-NEXT:    call void @__tsan_write4(ptr @x)
; NODE-NEXT:    store i32 2, ptr @x
; PD-LABEL: define void @two_stores(
; PD:         store i32 1, ptr @x
; PD-NEXT:    call void @__tsan_write4_keep(ptr @x)
; PD-NEXT:    store i32 2, ptr @x
; AARCH64-LABEL: define void @two_stores(
; AARCH64-NOT:     __tsan_write4_miss2
; AARCH64:         call void @__tsan_write4(ptr @x)
; AARCH64-NEXT:    store i32 1, ptr @x
; AARCH64-NEXT:    call void @__tsan_write4(ptr @x)
; AARCH64-NEXT:    store i32 2, ptr @x
; PD-VER-LABEL: define void @two_stores(
; PD-VER-NOT:     %tsan.thr
; PD-VER:         call void @__tsan_write4(ptr @x)
; PD-VER-NEXT:    store i32 1, ptr @x
; PD-VER-NEXT:    call void @__tsan_write4(ptr @x)
; PD-VER-NEXT:    store i32 2, ptr @x
entry:
  store i32 1, ptr @x, align 4
  store i32 2, ptr @x, align 4
  ret void
}

; A write covers a later read of the same bytes; the read's test uses the read
; miss entry.
define i32 @store_then_load() sanitize_thread {
; VER-LABEL: define i32 @store_then_load(
; VER:         call void @__tsan_write4(ptr @x)
; VER:         call void @__tsan_read4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER:         %v = load i32, ptr @x
entry:
  store i32 1, ptr @x, align 4
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; Merging is off under the flag: no widened call.
define void @merge_pair() sanitize_thread {
; MERGE-LABEL: define void @merge_pair(
; MERGE:         call void @__tsan_write8_merged(ptr @s)
; MERGE-VER-LABEL: define void @merge_pair(
; MERGE-VER-NOT:   call void @__tsan_write8
; MERGE-VER:       call void @__tsan_write4(ptr @s)
; MERGE-VER:       call void @__tsan_write4(ptr getelementptr inbounds (i8, ptr @s, i64 4))
; MERGE-VER-NOT:   call void @__tsan_write8
; MERGE-VER:       ret void
entry:
  store i32 1, ptr @s, align 8
  store i32 2, ptr getelementptr inbounds (i8, ptr @s, i64 4), align 4
  ret void
}

; Loop ranges are off under the flag: the loop keeps its per-iteration check.
define void @fill(ptr %a, i64 %n) sanitize_thread {
; RANGES-LABEL: define void @fill(
; RANGES:         call void @__tsan_write_range_all(ptr %a, i64
; RANGES-VER-LABEL: define void @fill(
; RANGES-VER-NOT:   __tsan_write_range_all
; RANGES-VER:     body:
; RANGES-VER:       call void @__tsan_write4(ptr %p)
; RANGES-VER-NEXT:  store i32 0, ptr %p
; RANGES-VER-NOT:   __tsan_write_range_all
; RANGES-VER:       ret void
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 0, ptr %p, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; A chain: the third store's cover is the second, itself covered; every
; covered access keeps its test.
define void @chain() sanitize_thread {
; VER-LABEL: define void @chain(
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 1, ptr @x
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER:         store i32 2, ptr @x
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER:         store i32 3, ptr @x
entry:
  store i32 1, ptr @x, align 4
  store i32 2, ptr @x, align 4
  store i32 3, ptr @x, align 4
  ret void
}

; Covered, but the test takes only aligned accesses of 1-8 bytes: the
; under-aligned store and the 16-byte store keep their plain calls.
define void @fallbacks() sanitize_thread {
; VER-LABEL: define void @fallbacks(
; VER-NOT:     _miss2
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 1, ptr @x
; VER-NEXT:    call void @__tsan_unaligned_write4(ptr @x)
; VER-NEXT:    store i32 2, ptr @x, align 1
; VER-NEXT:    call void @__tsan_write16(ptr @v16)
; VER-NEXT:    store <4 x i32> zeroinitializer, ptr @v16
; VER-NEXT:    call void @__tsan_write16(ptr @v16)
; VER-NEXT:    store <4 x i32> <i32 1, i32 1, i32 1, i32 1>, ptr @v16
; VER-NOT:     _miss2
; VER:         ret void
entry:
  store i32 1, ptr @x, align 4
  store i32 2, ptr @x, align 1
  store <4 x i32> zeroinitializer, ptr @v16, align 16
  store <4 x i32> <i32 1, i32 1, i32 1, i32 1>, ptr @v16, align 16
  ret void
}

; A compound read-write of @x after a store to it: covered, but checked by the
; compound entry, which the test does not take.
define void @compound() sanitize_thread {
; COMPOUND-LABEL: define void @compound(
; COMPOUND-NOT:     _miss2
; COMPOUND:         call void @__tsan_read_write4(ptr @x)
; COMPOUND-NOT:     _miss2
; COMPOUND:         ret void
entry:
  store i32 1, ptr @x, align 4
  %v = load i32, ptr @x, align 4
  %w = add i32 %v, 1
  store i32 %w, ptr @x, align 4
  ret void
}

; The cover runs before the loop, as a peeled first iteration does. The
; covered store and load in the loop (the load's cover is the store, whose
; root is the cover) get their shadow address and access bits computed once,
; in the preheader (one shadow address for both), the load's with the read
; bit; in the loop, each test only reads the fast state and the cells. (The
; accesses of a block are instrumented last to first, so the load's bits come
; before the store's.)
define i32 @cover_before_loop(i32 %n) sanitize_thread {
; VER-LABEL: define i32 @cover_before_loop(
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 0, ptr @x
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER-NOT:     inttoptr
; VER:         or i32 %{{.*}}, 1073741824
; VER-NOT:     inttoptr
; VER:         trunc i64 %{{.*}} to i32
; VER-NEXT:    br label %loop
; VER:       loop:
; VER-NOT:     inttoptr
; VER:         load volatile i32, ptr %tsan.thr
; VER-NOT:     inttoptr
; VER:         load volatile <4 x i32>, ptr %tsan.shadow
; VER-NOT:     inttoptr
; VER:         call void @__tsan_write4_miss2(
; VER-NOT:     inttoptr
; VER:         store i32 %i, ptr @x
; VER-NOT:     inttoptr
; VER:         call void @__tsan_read4_miss2(
; VER-NOT:     inttoptr
; VER:         %v = load i32, ptr @x
; VER:         ret i32
entry:
  store i32 0, ptr @x, align 4
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr @x, align 4
  %v = load i32, ptr @x, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %v
}

; Twin: the loop's pointer is defined in the loop. Nothing can be computed in
; front of it; each test computes its own shadow address.
define i32 @cover_before_loop_ptr_in_loop(i32 %n) sanitize_thread {
; VER-LABEL: define i32 @cover_before_loop_ptr_in_loop(
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 0, ptr @x
; VER-NEXT:    br label %loop
; VER:       loop:
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr %p,
; VER:         store i32 %i, ptr %p
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER:         call void @__tsan_read4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr %p,
; VER:         %v = load i32, ptr %p
entry:
  store i32 0, ptr @x, align 4
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %p = getelementptr i8, ptr @x, i64 0
  store i32 %i, ptr %p, align 4
  %v = load i32, ptr %p, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %v
}

; Twin: the cover runs in the loop. There is nothing to save by computing in
; front of the loop; each test computes its own shadow address.
define i32 @cover_in_loop(i32 %n) sanitize_thread {
; VER-LABEL: define i32 @cover_in_loop(
; VER-NOT:     inttoptr
; VER:       loop:
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 0, ptr @x
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER:         store i32 %i, ptr @x
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER:         call void @__tsan_read4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER:         %v = load i32, ptr @x
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 0, ptr @x, align 4
  store i32 %i, ptr @x, align 4
  %v = load i32, ptr @x, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %v
}

; A nest the cover runs before: computed in front of the outer loop.
define void @cover_before_nest(i32 %n, i32 %m) sanitize_thread {
; VER-LABEL: define void @cover_before_nest(
; VER:         store i32 0, ptr @x
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER:         br label %outer
; VER:       outer:
; VER-NOT:     inttoptr
; VER:       inner:
; VER-NOT:     inttoptr
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER:         store i32 %i, ptr @x
entry:
  store i32 0, ptr @x, align 4
  br label %outer
outer:
  %j = phi i32 [ 0, %entry ], [ %j.next, %outer.latch ]
  br label %inner
inner:
  %i = phi i32 [ 0, %outer ], [ %i.next, %inner ]
  store i32 %i, ptr @x, align 4
  %i.next = add i32 %i, 1
  %idone = icmp eq i32 %i.next, %m
  br i1 %idone, label %outer.latch, label %inner
outer.latch:
  %j.next = add i32 %j, 1
  %jdone = icmp eq i32 %j.next, %n
  br i1 %jdone, label %exit, label %outer
exit:
  ret void
}

; An argument pointer is defined everywhere in the function: computed in front
; of the loop.
define void @arg_cover_before_loop(ptr %a, i32 %n) sanitize_thread {
; VER-LABEL: define void @arg_cover_before_loop(
; VER:         call void @__tsan_write4(ptr %a)
; VER-NEXT:    store i32 0, ptr %a
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER:         br label %loop
; VER:       loop:
; VER-NOT:     inttoptr
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr %a,
; VER:         store i32 %i, ptr %a
entry:
  store i32 0, ptr %a, align 4
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr %a, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; A loop entered from two blocks has no preheader: nothing is computed in
; front of it.
define void @cover_before_loop_no_preheader(i1 %c, i32 %n) sanitize_thread {
; VER-LABEL: define void @cover_before_loop_no_preheader(
; VER:         store i32 0, ptr @x
; VER-NOT:     inttoptr
; VER:       loop:
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER:         store i32 %i, ptr @x
entry:
  store i32 0, ptr @x, align 4
  br i1 %c, label %a, label %b
a:
  br label %loop
b:
  br label %loop
loop:
  %i = phi i32 [ 0, %a ], [ 1, %b ], [ %i.next, %loop ]
  store i32 %i, ptr @x, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; The cover's address is the same in every iteration, so the loop guard may
; take it; the covered store keeps its hit test, not the guard's skip. The
; cover runs in the loop too, so the test computes its shadow address there.
define void @loop_cover(i32 %k) sanitize_thread {
; VER-LABEL: define void @loop_cover(
; VER-NOT:     inttoptr
; VER:       loop:
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 %i, ptr @x
; VER:         %tsan.shadow{{[0-9]*}} = inttoptr
; VER:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER:         store i32 %i, ptr @x
; LG-LABEL: define void @loop_cover(
; LG:         %tsan.lg.gen{{[0-9]*}} = load atomic volatile i64, ptr @__tsan_shadow_generation
; LG:         call void @__tsan_write4(ptr @x)
; LG:         store i32 %i, ptr @x
; LG-NOT:     %tsan.lg.gen
; LG:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; LG:         store i32 %i, ptr @x
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr @x, align 4
  store i32 %i, ptr @x, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; Batching: the covered store to @x keeps its own test and ends the run; the
; accesses before and after it are batched apart.
define void @batch_run() sanitize_thread {
; BATCH-LABEL: define void @batch_run(
; BATCH:         call preserve_mostcc i32 {{@__tsan_check_batch2\(i64 [0-9]+, |@__tsan_check_batch_w4w4\(}}ptr @x, ptr @y)
; BATCH:         call void @__tsan_write4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; BATCH:         store i32 3, ptr @x
; BATCH:         call preserve_mostcc i32 {{@__tsan_check_batch2\(i64 [0-9]+, |@__tsan_check_batch_w4w4\(}}ptr @z, ptr @u)
entry:
  store i32 1, ptr @x, align 4
  store i32 2, ptr @y, align 4
  store i32 3, ptr @x, align 4
  store i32 4, ptr @z, align 4
  store i32 5, ptr @u, align 4
  ret void
}

; Two covered loads: after GVN, still two reads of the fast state and of the
; shadow cells.
define i32 @two_loads() sanitize_thread {
; GVN-LABEL: define i32 @two_loads(
; GVN:         call void @__tsan_write4(ptr @x)
; GVN:         load volatile i32, ptr %tsan.thr{{[0-9]*}}
; GVN:         load volatile <4 x i32>
; GVN:         call void @__tsan_read4_miss2(
; GVN:         load volatile i32, ptr %tsan.thr{{[0-9]*}}
; GVN:         load volatile <4 x i32>
; GVN:         call void @__tsan_read4_miss2(
; GVN:         ret i32
entry:
  store i32 1, ptr @x, align 4
  %a = load volatile i32, ptr @x, align 4
  %b = load volatile i32, ptr @x, align 4
  %s = add i32 %a, %b
  ret i32 %s
}
