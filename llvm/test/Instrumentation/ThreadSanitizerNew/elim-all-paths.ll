; -tsan-de-all-paths: after dominance, an access is covered when every path
; that reaches it has checked its location since the last instruction that may
; release, though no single check dominates it. Removal mode deletes the covered
; check, and every remaining check of the address keeps its record on a race
; (APD prefix); verified mode keeps the covered check as the inline hit test
; (VER prefix). Each has its control without the flag (DOM, VERC prefixes).
; Without dominance the flag does nothing (NODOM prefix); with post-dominance,
; loop ranges and merging on, the diamond is still covered (FULL prefix).
; Each covered case has a twin, differing in one thing, where the access stays.

; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-all-paths -S | FileCheck %s --check-prefix=APD
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefix=DOM
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-all-paths -tsan-de-verified -S | FileCheck %s --check-prefix=VER
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -tsan-de-verified -S | FileCheck %s --check-prefix=VERC
; RUN: opt < %s -passes=tsan -tsan-de-all-paths -S | FileCheck %s --check-prefix=NODOM
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-loop-ranges -tsan-de-merge -tsan-de-all-paths -S | FileCheck %s --check-prefix=FULL

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@y = global i32 0, align 4
@s = global [2 x i32] zeroinitializer, align 8
@m = global [40 x i8] zeroinitializer, align 8
@cv = global [48 x i8] zeroinitializer, align 8

; nounwind, so that the calls stay calls (a may-unwind call becomes an invoke).
declare void @unknown() nounwind
declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare i32 @pthread_cond_wait(ptr, ptr) nounwind
declare i32 @setjmp(ptr) returns_twice

; Both arms write @x and neither dominates the join: the join's read is
; covered. In removal mode both arm checks keep their record.
define i32 @diamond(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @diamond(
; APD:         call void @__tsan_write4_keep(ptr @x)
; APD-NEXT:    store i32 1, ptr @x
; APD:         call void @__tsan_write4_keep(ptr @x)
; APD-NEXT:    store i32 2, ptr @x
; APD:       join:
; APD-NEXT:    %v = load i32, ptr @x
; DOM-LABEL: define i32 @diamond(
; DOM:         call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 1, ptr @x
; DOM:         call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 2, ptr @x
; DOM:       join:
; DOM-NEXT:    call void @__tsan_read4(ptr @x)
; DOM-NEXT:    %v = load i32, ptr @x
; VER-LABEL: define i32 @diamond(
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 1, ptr @x
; VER:         call void @__tsan_write4(ptr @x)
; VER-NEXT:    store i32 2, ptr @x
; VER:       join:
; VER-NOT:     call void @__tsan_read4(ptr @x)
; VER:         call void @__tsan_read4_miss2(ptr %tsan.thr{{[0-9]*}}, ptr @x,
; VER-NOT:     call void @__tsan_read4(ptr @x)
; VER:         %v = load i32, ptr @x
; VERC-LABEL: define i32 @diamond(
; VERC:       join:
; VERC-NEXT:    call void @__tsan_read4(ptr @x)
; VERC-NEXT:    %v = load i32, ptr @x
; NODOM-LABEL: define i32 @diamond(
; NODOM:       join:
; NODOM-NEXT:    call void @__tsan_read4(ptr @x)
; NODOM-NEXT:    %v = load i32, ptr @x
; FULL-LABEL: define i32 @diamond(
; FULL:         call void @__tsan_write4_keep(ptr @x)
; FULL-NEXT:    store i32 1, ptr @x
; FULL:         call void @__tsan_write4_keep(ptr @x)
; FULL-NEXT:    store i32 2, ptr @x
; FULL:       join:
; FULL-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; Twin: one arm writes another variable, so one path reaches the join
; unchecked.
define i32 @one_arm_unchecked(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @one_arm_unchecked(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @y, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; A write at the join is covered by writes on both arms.
define void @diamond_write_join(i1 %c) sanitize_thread {
; APD-LABEL: define void @diamond_write_join(
; APD:         call void @__tsan_write4_keep(ptr @x)
; APD-NEXT:    store i32 1, ptr @x
; APD:         call void @__tsan_write4_keep(ptr @x)
; APD-NEXT:    store i32 2, ptr @x
; APD:       join:
; APD-NEXT:    store i32 3, ptr @x
; DOM-LABEL: define void @diamond_write_join(
; DOM:       join:
; DOM-NEXT:    call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 3, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4
  br label %join
join:
  store i32 3, ptr @x, align 4
  ret void
}

; Twin: reads on both arms do not cover a write.
define void @reads_then_write(i1 %c) sanitize_thread {
; APD-LABEL: define void @reads_then_write(
; APD:       join:
; APD-NEXT:    call void @__tsan_write4(ptr @x)
; APD-NEXT:    store i32 3, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  %va = load i32, ptr @x, align 4
  br label %join
b:
  %vb = load i32, ptr @x, align 4
  br label %join
join:
  store i32 3, ptr @x, align 4
  ret void
}

; A release after the check on one arm: that path reaches the join with
; nothing checked since, and the read stays.
define i32 @release_after_check(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @release_after_check(
; APD:         call void @__tsan_write4(ptr @x)
; APD-NEXT:    store i32 1, ptr @x
; APD:         call void @__tsan_write4(ptr @x)
; APD-NEXT:    store i32 2, ptr @x
; APD-NEXT:    call i32 @pthread_mutex_unlock(ptr @m)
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
  %r = call i32 @pthread_mutex_unlock(ptr @m)
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; Twin: the release before the check; the arm checks again after it.
define i32 @release_before_check(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @release_before_check(
; APD:         call void @__tsan_write4_keep(ptr @x)
; APD-NEXT:    store i32 1, ptr @x
; APD:         call i32 @pthread_mutex_unlock(ptr @m)
; APD-NEXT:    call void @__tsan_write4_keep(ptr @x)
; APD-NEXT:    store i32 2, ptr @x
; APD:       join:
; APD-NEXT:    %v = load i32, ptr @x
; DOM-LABEL: define i32 @release_before_check(
; DOM:       join:
; DOM-NEXT:    call void @__tsan_read4(ptr @x)
; DOM-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  %r = call i32 @pthread_mutex_unlock(ptr @m)
  store i32 2, ptr @x, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; One-byte writes do not cover a four-byte read.
define i32 @narrow_cover(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @narrow_cover(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i8 1, ptr @x, align 4
  br label %join
b:
  store i8 2, ptr @x, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; Twin: four-byte writes cover a one-byte read at the same address.
define i8 @wide_cover(i1 %c) sanitize_thread {
; APD-LABEL: define i8 @wide_cover(
; APD:       join:
; APD-NEXT:    %v = load i8, ptr @x
; DOM-LABEL: define i8 @wide_cover(
; DOM:       join:
; DOM-NEXT:    call void @__tsan_read1(ptr @x)
; DOM-NEXT:    %v = load i8, ptr @x
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4
  br label %join
join:
  %v = load i8, ptr @x, align 4
  ret i8 %v
}

; Three different instructions compute @s + 4; the address is the same base and
; offset on every path, so the join's read is covered.
define i32 @same_offset_distinct_geps(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @same_offset_distinct_geps(
; APD:       join:
; APD-NEXT:    %pj = getelementptr inbounds i8, ptr @s, i64 4
; APD-NEXT:    %v = load i32, ptr %pj
; DOM-LABEL: define i32 @same_offset_distinct_geps(
; DOM:       join:
; DOM-NEXT:    %pj = getelementptr inbounds i8, ptr @s, i64 4
; DOM-NEXT:    call void @__tsan_read4(ptr %pj)
entry:
  br i1 %c, label %a, label %b
a:
  %pa = getelementptr inbounds i8, ptr @s, i64 4
  store i32 1, ptr %pa, align 4
  br label %join
b:
  %pb = getelementptr inbounds i8, ptr @s, i64 4
  store i32 2, ptr %pb, align 4
  br label %join
join:
  %pj = getelementptr inbounds i8, ptr @s, i64 4
  %v = load i32, ptr %pj, align 4
  ret i32 %v
}

; Twin: the arms write @s + 0 and the join reads @s + 4.
define i32 @other_offset(i1 %c) sanitize_thread {
; APD-LABEL: define i32 @other_offset(
; APD:       join:
; APD-NEXT:    %pj = getelementptr inbounds i8, ptr @s, i64 4
; APD-NEXT:    call void @__tsan_read4(ptr %pj)
entry:
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @s, align 8
  br label %join
b:
  store i32 2, ptr @s, align 8
  br label %join
join:
  %pj = getelementptr inbounds i8, ptr @s, i64 4
  %v = load i32, ptr %pj, align 4
  ret i32 %v
}

; The condition-variable wait: a check, then a loop that waits (a release and
; an acquire) and checks again, then the access after the loop. Each path to
; it has checked @x since its last wait, but neither check dominates it with
; nothing in between: the entry's check is followed by a wait on the path
; through the loop, and the loop's check is skipped on the path around it.
define i32 @condwait() sanitize_thread {
; APD-LABEL: define i32 @condwait(
; APD:         call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v0 = load i32, ptr @x
; APD:       wait:
; APD-NEXT:    call i32 @pthread_cond_wait(ptr @cv, ptr @m)
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v1 = load i32, ptr @x
; APD:       done:
; APD-NEXT:    %v2 = load i32, ptr @x
; DOM-LABEL: define i32 @condwait(
; DOM:       done:
; DOM-NEXT:    call void @__tsan_read4(ptr @x)
; DOM-NEXT:    %v2 = load i32, ptr @x
; FULL-LABEL: define i32 @condwait(
; FULL:       done:
; FULL-NEXT:    %v2 = load i32, ptr @x
entry:
  %v0 = load i32, ptr @x, align 4
  %z0 = icmp eq i32 %v0, 0
  br i1 %z0, label %wait, label %done
wait:
  %r = call i32 @pthread_cond_wait(ptr @cv, ptr @m)
  %v1 = load i32, ptr @x, align 4
  %z1 = icmp eq i32 %v1, 0
  br i1 %z1, label %wait, label %done
done:
  %v2 = load i32, ptr @x, align 4
  ret i32 %v2
}

; Twin: the loop waits on another variable and does not check @x again.
define i32 @condwait_no_recheck() sanitize_thread {
; APD-LABEL: define i32 @condwait_no_recheck(
; APD:       done:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v2 = load i32, ptr @x
entry:
  %v0 = load i32, ptr @x, align 4
  %z0 = icmp eq i32 %v0, 0
  br i1 %z0, label %wait, label %done
wait:
  %r = call i32 @pthread_cond_wait(ptr @cv, ptr @m)
  %v1 = load i32, ptr @y, align 4
  %z1 = icmp eq i32 %v1, 0
  br i1 %z1, label %wait, label %done
done:
  %v2 = load i32, ptr @x, align 4
  ret i32 %v2
}

; A loop header reached from a check before the loop and from a re-check after
; the call in its body: covered on both incoming edges, found at the fixed
; point. The re-check itself follows the call and stays.
define void @loop_recheck(i32 %n) sanitize_thread {
; APD-LABEL: define void @loop_recheck(
; APD:       header:
; APD-NOT:     call void @__tsan_read4
; APD:         %v1 = load i32, ptr @x
; APD:       body:
; APD-NEXT:    call void @unknown()
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v2 = load i32, ptr @x
; DOM-LABEL: define void @loop_recheck(
; DOM:       header:
; DOM:         call void @__tsan_read4(ptr @x)
; DOM-NEXT:    %v1 = load i32, ptr @x
entry:
  %v0 = load i32, ptr @x, align 4
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %body ]
  %v1 = load i32, ptr @x, align 4
  %inc = add i32 %i, 1
  %more = icmp slt i32 %inc, %n
  br i1 %more, label %body, label %exit
body:
  call void @unknown()
  %v2 = load i32, ptr @x, align 4
  br label %header
exit:
  ret void
}

; Twin: no re-check after the call, so the back edge brings nothing.
define void @loop_no_recheck(i32 %n) sanitize_thread {
; APD-LABEL: define void @loop_no_recheck(
; APD:       header:
; APD:         call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v1 = load i32, ptr @x
entry:
  %v0 = load i32, ptr @x, align 4
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %body ]
  %v1 = load i32, ptr @x, align 4
  %inc = add i32 %i, 1
  %more = icmp slt i32 %inc, %n
  br i1 %more, label %body, label %exit
body:
  call void @unknown()
  br label %header
exit:
  ret void
}

; Nothing checks @x before the loop: the read in the loop is not covered by
; its own check in the previous iteration, which would be gone.
define void @loop_self(i32 %n) sanitize_thread {
; APD-LABEL: define void @loop_self(
; APD:       header:
; APD:         call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %header ]
  %v = load i32, ptr @x, align 4
  %inc = add i32 %i, 1
  %more = icmp slt i32 %inc, %n
  br i1 %more, label %header, label %exit
exit:
  ret void
}

; A loop-carried pointer: the write in the previous iteration was to another
; element, and the write before the loop names %a, not %p. Nothing kills the
; latch's fact at the header: the entry edge brings no fact about %p, and the
; meet intersects, so a meet that dropped the entry edge would cover the read
; here (and trip the pass's assertion). (The write is in its own block: stock
; drops a read that a write to the same address follows in one block.)
define void @loop_carried_ptr(ptr %a, i32 %n) sanitize_thread {
; APD-LABEL: define void @loop_carried_ptr(
; APD:       header:
; APD:         call void @__tsan_read4(ptr %p)
; APD-NEXT:    %v = load i32, ptr %p
entry:
  store i32 0, ptr %a, align 4
  br label %header
header:
  %p = phi ptr [ %a, %entry ], [ %q, %latch ]
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  %v = load i32, ptr %p, align 4
  br label %latch
latch:
  store i32 %i, ptr %p, align 4
  %q = getelementptr inbounds i32, ptr %p, i64 1
  %inc = add i32 %i, 1
  %more = icmp slt i32 %inc, %n
  br i1 %more, label %header, label %exit
exit:
  ret void
}

; A function that calls setjmp is left alone: its second return enters a block
; by no edge of the CFG.
define i32 @setjmp_diamond(i1 %c, ptr %buf) sanitize_thread {
; APD-LABEL: define i32 @setjmp_diamond(
; APD:       join:
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %v = load i32, ptr @x
entry:
  %r = call i32 @setjmp(ptr %buf)
  br i1 %c, label %a, label %b
a:
  store i32 1, ptr @x, align 4
  br label %join
b:
  store i32 2, ptr @x, align 4
  br label %join
join:
  %v = load i32, ptr @x, align 4
  ret i32 %v
}

; A read, an acquisition, the same read, and a call that may release, as a loop
; body. Dominance may cross the acquisition, but its path condition takes in
; every path from the first read to the second, and in a loop those include the
; path around the back edge, through the call and through the first read again:
; it keeps the second read. The dataflow sees only the acquisition since the
; first read's check, on every path. (memcached's heaviest site has this shape.)
define void @loop_lock_reread(i32 %n) sanitize_thread {
; APD-LABEL: define void @loop_lock_reread(
; APD:         call void @__tsan_read4(ptr @x)
; APD-NEXT:    %a = load i32, ptr @x
; APD-NEXT:    call i32 @pthread_mutex_lock(ptr @m)
; APD-NEXT:    %b = load i32, ptr @x
; DOM-LABEL: define void @loop_lock_reread(
; DOM:         call i32 @pthread_mutex_lock(ptr @m)
; DOM-NEXT:    call void @__tsan_read4(ptr @x)
; DOM-NEXT:    %b = load i32, ptr @x
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %header ]
  %a = load i32, ptr @x, align 4
  %r = call i32 @pthread_mutex_lock(ptr @m)
  %b = load i32, ptr @x, align 4
  call void @unknown()
  %inc = add i32 %i, 1
  %more = icmp slt i32 %inc, %n
  br i1 %more, label %header, label %exit
exit:
  ret void
}

; Twin: a release instead of the acquisition. The second read stays.
define void @loop_unlock_reread(i32 %n) sanitize_thread {
; APD-LABEL: define void @loop_unlock_reread(
; APD:         call i32 @pthread_mutex_unlock(ptr @m)
; APD-NEXT:    call void @__tsan_read4(ptr @x)
; APD-NEXT:    %b = load i32, ptr @x
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %header ]
  %a = load i32, ptr @x, align 4
  %r = call i32 @pthread_mutex_unlock(ptr @m)
  %b = load i32, ptr @x, align 4
  call void @unknown()
  %inc = add i32 %i, 1
  %more = icmp slt i32 %inc, %n
  br i1 %more, label %header, label %exit
exit:
  ret void
}
