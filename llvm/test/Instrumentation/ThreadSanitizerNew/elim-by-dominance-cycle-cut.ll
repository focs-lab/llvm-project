; -tsan-de-cycle-cut: when the removed access lies on a cycle, only the cycles
; that avoid its cover's block are scanned for synchronization. A cycle that
; enters the cover's block runs the cover again, and the access's next
; execution relies on that run. Without the flag every cycle through the
; access is scanned, and a lock taken and released around the pair in each
; iteration keeps the access although its cover runs in the same iteration.
;
; Positives (removed only with the flag): the cover before the access in the
; same block, or in the loop header that every cycle passes, or in a loop
; header whose exit leads to the access. Negatives (kept either way): the cover
; before the loop, and an inner cycle that avoids the cover; both would lose
; the race a later iteration has after the release. Under dominance the walk
; from the cover to the access is bounded the same way; its negatives put the
; release on a path from the cover to the access that does not pass the
; cover's block again -- in a side block, in the latch of the cover's loop when
; the latch also leaves the loop for the access, and on an inner cycle
; reached only through its back edge.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefixes=DOM,DOM-NOCUT
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-cycle-cut -S | FileCheck %s --check-prefixes=DOM,DOM-CUT
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -S | FileCheck %s --check-prefixes=PD,PD-NOCUT
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -tsan-de-cycle-cut -S | FileCheck %s --check-prefixes=PD,PD-CUT

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@m = global i64 0, align 8
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @setjmp(ptr) returns_twice

; Positive: lock; cover; access; unlock -- all in one block of the loop.
; DOM-LABEL:     @dom_cover_same_block
; DOM-NOCUT:           call void @__tsan_write4(ptr @x)
; DOM-CUT:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-NOCUT-NEXT: call void @__tsan_write4(ptr @x)
; DOM-NOCUT-NEXT: store i32 2, ptr @x
; DOM-CUT-NEXT:  store i32 2, ptr @x
define void @dom_cover_same_block(i32 %n) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %loop ]
  %l = call i32 @pthread_mutex_lock(ptr @m)
  store i32 1, ptr @x, align 4
  store i32 2, ptr @x, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; Positive: the cover in the header, the access in the body, the unlock in
; the latch; every cycle through the body passes the header, and so does every
; path from the header to the body other than the direct edge.
; DOM-LABEL:     @dom_cover_in_header
; DOM-NOCUT:           call void @__tsan_write4(ptr @x)
; DOM-CUT:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         body:
; DOM-NOCUT-NEXT: call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_cover_in_header(i32 %n, i1 %b) sanitize_thread {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  br i1 %b, label %body, label %latch
body:
  store i32 2, ptr @x, align 4
  br label %latch
latch:
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %header, label %exit
exit:
  ret void
}

; Negative: an unlock on a path from the cover to the access that does not
; pass the cover's block again.
; DOM-LABEL:     @dom_release_between_cover_and_access
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         body:
; DOM-NEXT:      call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_release_between_cover_and_access(i32 %n, i1 %b) sanitize_thread {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  br i1 %b, label %body, label %side
side:
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  br label %body
body:
  store i32 2, ptr @x, align 4
  br label %latch
latch:
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %header, label %exit
exit:
  ret void
}

; Negative: the latch releases and then either returns to the cover's block
; or leaves the loop for the access, which is on no cycle. Only the walk from
; the cover to the access sees the unlock; skipping the latches of the
; cover's loop would lose the race.
; DOM-LABEL:     @dom_latch_enters_body_around_cover
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         body:
; DOM-NEXT:      call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_latch_enters_body_around_cover(i32 %n, i1 %b) sanitize_thread {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  br i1 %b, label %body, label %latch
latch:
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %header, label %body
body:
  store i32 2, ptr @x, align 4
  ret void
}

; Negative: the unlock is on an inner cycle between the cover and the access,
; reached only through that cycle's back edge.
; DOM-LABEL:     @dom_release_on_inner_cycle_between
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         body:
; DOM-NEXT:      call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_release_on_inner_cycle_between(i32 %n) sanitize_thread {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  br label %inner
inner:
  %again = call i1 @more()
  br i1 %again, label %inner.latch, label %body
inner.latch:
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  br label %inner
body:
  store i32 2, ptr @x, align 4
  br label %latch
latch:
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %header, label %exit
exit:
  ret void
}

; Positive: the cover in the loop header, the access after the loop, reached
; straight from the header; the unlock in the latch lies only on paths that
; return to the cover's block.
; DOM-LABEL:     @dom_access_after_loop
; DOM-NOCUT:           call void @__tsan_write4(ptr @x)
; DOM-CUT:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         after:
; DOM-NOCUT-NEXT: call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_access_after_loop(i32 %n) sanitize_thread {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  %c = icmp slt i32 %i, %n
  br i1 %c, label %latch, label %after
latch:
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %inc = add i32 %i, 1
  br label %header
after:
  store i32 2, ptr @x, align 4
  ret void
}

; Negative: the cover runs once, before the loop; the second iteration's
; store follows an unlock.
; DOM-LABEL:     @dom_cover_before_loop
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         loop:
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_cover_before_loop(i32 %n) sanitize_thread {
entry:
  store i32 1, ptr @x, align 4
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %loop ]
  store i32 2, ptr @x, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; Negative: the cover in the outer header, the access on an inner cycle
; that releases and never passes the header.
; DOM-LABEL:     @dom_inner_cycle_avoids_cover
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         inner:
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_inner_cycle_avoids_cover(i32 %n, i1 %b) sanitize_thread {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  br label %inner
inner:
  store i32 2, ptr @x, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %again = call i1 @more()
  br i1 %again, label %inner, label %latch
latch:
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %header, label %exit
exit:
  ret void
}
declare i1 @more() nosync willreturn

; Negative: the inner cycle that avoids the cover has two blocks, and the
; unlock is in the second one, not in the access's own block.
; DOM-LABEL:     @dom_two_block_cycle_avoids_cover
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         inner:
; DOM-NEXT:      call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_two_block_cycle_avoids_cover(i32 %n) sanitize_thread {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  br label %inner
inner:
  store i32 2, ptr @x, align 4
  br label %inner.latch
inner.latch:
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %again = call i1 @more()
  br i1 %again, label %inner, label %latch
latch:
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %header, label %exit
exit:
  ret void
}

; Positive twin: the unlock moves to the outer latch, on the cycles that pass
; the cover; the inner cycle is clean.
; DOM-LABEL:     @dom_two_block_cycle_clean
; DOM-NOCUT:           call void @__tsan_write4(ptr @x)
; DOM-CUT:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         inner:
; DOM-NOCUT-NEXT: call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_two_block_cycle_clean(i32 %n) sanitize_thread {
entry:
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  br label %inner
inner:
  store i32 2, ptr @x, align 4
  br label %inner.latch
inner.latch:
  %again = call i1 @more()
  br i1 %again, label %inner, label %latch
latch:
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  br i1 %c, label %header, label %exit
exit:
  ret void
}

; A function that calls a returns_twice function keeps the full scan: a
; second return enters a block in its middle, past a cover there.
; DOM-LABEL:     @dom_returns_twice_keeps_full_scan
; DOM:         loop:
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-NEXT:      call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_returns_twice_keeps_full_scan(i32 %n, ptr %buf) sanitize_thread {
entry:
  %s = call i32 @setjmp(ptr %buf)
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %loop ]
  %l = call i32 @pthread_mutex_lock(ptr @m)
  store i32 1, ptr @x, align 4
  store i32 2, ptr @x, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; The same for __builtin_setjmp, which lowers to llvm.eh.sjlj.setjmp and
; carries no returns_twice attribute.
; DOM-LABEL:     @dom_builtin_setjmp_keeps_full_scan
; DOM:         loop:
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-NEXT:      call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_builtin_setjmp_keeps_full_scan(i32 %n, ptr %buf) sanitize_thread {
entry:
  %s = call i32 @llvm.eh.sjlj.setjmp(ptr %buf)
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %loop ]
  %l = call i32 @pthread_mutex_lock(ptr @m)
  store i32 1, ptr @x, align 4
  store i32 2, ptr @x, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %inc = add i32 %i, 1
  %c = icmp slt i32 %inc, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
declare i32 @llvm.eh.sjlj.setjmp(ptr)

; The walk from the cover to the access keeps its full extent in a function
; that calls a returns_twice function, as the cycle scan does: the shape of
; @dom_access_after_loop, with a setjmp before the loop.
; DOM-LABEL:     @dom_after_loop_returns_twice_keeps_full_walk
; DOM:           call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM:         after:
; DOM-NEXT:      call void @__tsan_write4(ptr @x)
; DOM-NEXT:      store i32 2, ptr @x
define void @dom_after_loop_returns_twice_keeps_full_walk(i32 %n, ptr %buf) sanitize_thread {
entry:
  %s = call i32 @setjmp(ptr %buf)
  br label %header
header:
  %i = phi i32 [ 0, %entry ], [ %inc, %latch ]
  store i32 1, ptr @x, align 4
  %c = icmp slt i32 %i, %n
  br i1 %c, label %latch, label %after
latch:
  %u = call i32 @pthread_mutex_unlock(ptr @m)
  %inc = add i32 %i, 1
  br label %header
after:
  store i32 2, ptr @x, align 4
  ret void
}

; Post-dominance, positive: access; cover; lock -- one block of a counted
; loop. The cover runs after the access in every iteration.
; PD-LABEL:      @pd_cover_same_block
; PD-NOCUT:      call void @__tsan_write4(ptr @x)
; PD-NOCUT-NEXT: store i32 1, ptr @x
; PD-CUT-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; PD-CUT:        store i32 1, ptr @x
; PD-NOCUT-NEXT:       call void @__tsan_write4(ptr @x)
; PD-CUT-NEXT:       call void @__tsan_write4_keep(ptr @x)
; PD-NEXT:       store i32 2, ptr @x
define void @pd_cover_same_block(i32 %n) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %loop ]
  store i32 1, ptr @x, align 4
  store i32 2, ptr @x, align 4
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %inc = add nuw nsw i32 %i, 1
  %c = icmp ult i32 %inc, %n
  br i1 %c, label %loop, label %exit
exit:
  ret void
}

; Post-dominance, negative: the cover runs once, after the loop; the first
; iteration's store is followed by a lock before it.
; PD-LABEL:      @pd_cover_after_loop
; PD:          loop:
; PD:            call void @__tsan_write4(ptr @x)
; PD-NEXT:       store i32 1, ptr @x
; PD:          exit:
; PD-NEXT:       call void @__tsan_write4(ptr @x)
; PD-NEXT:       store i32 2, ptr @x
define void @pd_cover_after_loop(i32 %n) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %loop ]
  store i32 1, ptr @x, align 4
  %l = call i32 @pthread_mutex_lock(ptr @m)
  %inc = add nuw nsw i32 %i, 1
  %c = icmp ult i32 %inc, %n
  br i1 %c, label %loop, label %exit
exit:
  store i32 2, ptr @x, align 4
  ret void
}
