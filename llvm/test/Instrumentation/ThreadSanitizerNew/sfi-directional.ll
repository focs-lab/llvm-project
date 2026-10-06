; Callees are nounwind, as clang emits them for C: post-dominance refuses a
; plain call that may unwind.
; -tsan-sfi-directional: the summary of a callee records which ways it may
; synchronize, so dominance crosses a call that may only acquire and
; post-dominance one that may only release, as they cross a lock or unlock
; made directly. The summary sees lock calls only with -tsan-sfi-judge-calls;
; without it every declaration counts as unknown and nothing changes.
;
; Each caller stores to @x, calls, and stores to @x again. Dominance removes
; the second store, post-dominance the first.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-sfi-judge-calls -S | FileCheck %s --check-prefixes=DOM,DOM-OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-sfi-directional -S | FileCheck %s --check-prefixes=DOM,DOM-OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-sfi-judge-calls -tsan-sfi-directional -S | FileCheck %s --check-prefixes=DOM,DOM-ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -tsan-sfi-judge-calls -S | FileCheck %s --check-prefixes=PD,PD-OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -tsan-sfi-judge-calls -tsan-sfi-directional -S | FileCheck %s --check-prefixes=PD,PD-ON

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4
@m = global i64 0, align 8

declare i32 @pthread_mutex_lock(ptr) nounwind
declare i32 @pthread_mutex_unlock(ptr) nounwind
declare void @unknown() nounwind

define internal void @lock_it() nounwind {
  %r = call i32 @pthread_mutex_lock(ptr @m)
  ret void
}
define internal void @unlock_it() nounwind {
  %r = call i32 @pthread_mutex_unlock(ptr @m)
  ret void
}
define internal void @lock_and_unlock() nounwind {
  %a = call i32 @pthread_mutex_lock(ptr @m)
  %b = call i32 @pthread_mutex_unlock(ptr @m)
  ret void
}
; Only releases, then waits for a flag nobody sets: it may not return.
define internal void @unlock_and_wait(ptr %flag) nounwind {
entry:
  %r = call i32 @pthread_mutex_unlock(ptr @m)
  br label %wait
wait:
  %v = load volatile i32, ptr %flag, align 4
  %z = icmp eq i32 %v, 0
  br i1 %z, label %wait, label %done
done:
  ret void
}
define internal void @lock_and_unknown() nounwind {
  %a = call i32 @pthread_mutex_lock(ptr @m)
  call void @unknown()
  ret void
}
; One level up: a wrapper of the wrapper.
define internal void @lock_it_twice_removed() nounwind {
  call void @lock_it()
  ret void
}
; A recursive pair that only acquires.
define internal void @lock_rec_a(i32 %n) nounwind {
  %r = call i32 @pthread_mutex_lock(ptr @m)
  %c = icmp eq i32 %n, 0
  br i1 %c, label %done, label %more
more:
  %n1 = sub i32 %n, 1
  call void @lock_rec_b(i32 %n1)
  br label %done
done:
  ret void
}
define internal void @lock_rec_b(i32 %n) nounwind {
  call void @lock_rec_a(i32 %n)
  ret void
}

; Dominance, positive: the callee may only acquire.
; DOM-LABEL:   @dom_across_lock_wrapper(
; DOM-OFF:           call void @__tsan_write4(ptr @x)
; DOM-ON:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-OFF:       call void @__tsan_write4(ptr @x)
; DOM-ON-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; DOM:           store i32 2, ptr @x
define void @dom_across_lock_wrapper() nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @lock_it()
  store i32 2, ptr @x, align 4
  ret void
}

; Dominance, positive: through two levels, and through an acquiring cycle.
; DOM-LABEL:   @dom_across_nested_and_recursive(
; DOM-OFF:           call void @__tsan_write4(ptr @x)
; DOM-ON:           call void @__tsan_write4_keep(ptr @x)
; DOM-NEXT:      store i32 1, ptr @x
; DOM-OFF-COUNT-2: call void @__tsan_write4(ptr @x)
; DOM-ON-NOT:    call void @__tsan_write4{{(_keep)?}}(ptr @x)
; DOM:           ret void
define void @dom_across_nested_and_recursive(i32 %n) nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @lock_it_twice_removed()
  store i32 2, ptr @x, align 4
  call void @lock_rec_a(i32 %n)
  store i32 3, ptr @x, align 4
  ret void
}

; Dominance, negatives: the callee may release, or do something unknown.
; DOM-LABEL:   @dom_across_unlock_wrapper(
; DOM:         call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 1, ptr @x
; DOM:         call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 2, ptr @x
define void @dom_across_unlock_wrapper() nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @unlock_it()
  store i32 2, ptr @x, align 4
  ret void
}
; DOM-LABEL:   @dom_across_lock_and_unlock(
; DOM:         call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 1, ptr @x
; DOM:         call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 2, ptr @x
define void @dom_across_lock_and_unlock() nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @lock_and_unlock()
  store i32 2, ptr @x, align 4
  ret void
}
; DOM-LABEL:   @dom_across_lock_and_unknown(
; DOM:         call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 1, ptr @x
; DOM:         call void @__tsan_write4(ptr @x)
; DOM-NEXT:    store i32 2, ptr @x
define void @dom_across_lock_and_unknown() nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @lock_and_unknown()
  store i32 2, ptr @x, align 4
  ret void
}

; Post-dominance, positive: the callee may only release, and returns.
; PD-LABEL:    @pd_across_unlock_wrapper(
; PD-OFF:        call void @__tsan_write4(ptr @x)
; PD-ON-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
; PD:            store i32 1, ptr @x
; PD-OFF:            call void @__tsan_write4(ptr @x)
; PD-ON:            call void @__tsan_write4_keep(ptr @x)
; PD-NEXT:       store i32 2, ptr @x
define void @pd_across_unlock_wrapper() nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @unlock_it()
  store i32 2, ptr @x, align 4
  ret void
}

; Post-dominance, negatives: the callee may acquire.
; PD-LABEL:    @pd_across_lock_wrapper(
; PD:          call void @__tsan_write4(ptr @x)
; PD-NEXT:     store i32 1, ptr @x
; PD:          call void @__tsan_write4(ptr @x)
; PD-NEXT:     store i32 2, ptr @x
define void @pd_across_lock_wrapper() nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @lock_it()
  store i32 2, ptr @x, align 4
  ret void
}
; PD-LABEL:    @pd_across_lock_and_unlock(
; PD:          call void @__tsan_write4(ptr @x)
; PD-NEXT:     store i32 1, ptr @x
; PD:          call void @__tsan_write4(ptr @x)
; PD-NEXT:     store i32 2, ptr @x
define void @pd_across_lock_and_unlock() nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @lock_and_unlock()
  store i32 2, ptr @x, align 4
  ret void
}

; Post-dominance, negative: the callee only releases, but may not return, so
; the cover after it may never run.
; PD-LABEL:    @pd_across_unlock_and_wait(
; PD:            call void @__tsan_write4(ptr @x)
; PD-NEXT:       store i32 1, ptr @x
; PD:            call void @__tsan_write4(ptr @x)
; PD-NEXT:       store i32 2, ptr @x
define void @pd_across_unlock_and_wait(ptr %flag) nounwind sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @unlock_and_wait(ptr %flag)
  store i32 2, ptr @x, align 4
  ret void
}
