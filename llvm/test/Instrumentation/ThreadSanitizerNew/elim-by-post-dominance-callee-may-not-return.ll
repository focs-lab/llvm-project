; Callees are nounwind, as clang emits them for C: post-dominance refuses a
; plain call that may unwind.
; Post-dominance may cross a call only if the callee returns, and a callee is
; known to return when neither it nor anything it calls has a cycle. A natural
; loop is not the only cycle: a cycle with two entries is invisible to
; LoopInfo, recursion is a cycle of the call graph, and a call through a
; pointer may reach either. Each of these callees is sync-free (or nosync), so
; only termination can keep the earlier store; dominance cannot take the later,
; wider store. (Soundness shape 38; shape 29 is the same within one function.)

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-postdom -S | FileCheck %s
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; Two entries, E1 and E2; spins while the flag stays zero.
define internal void @spin_two_entries(ptr %flag, i1 %c0) nounwind {
entry:
  br i1 %c0, label %E1, label %E2
E1:
  %v1 = load volatile i32, ptr %flag, align 4
  %t1 = icmp eq i32 %v1, 0
  br i1 %t1, label %E2, label %X
E2:
  %v2 = load volatile i32, ptr %flag, align 4
  %t2 = icmp eq i32 %v2, 0
  br i1 %t2, label %E1, label %X
X:
  ret void
}

; The same blocks without the back edges: no cycle, it returns.
define internal void @check_twice(ptr %flag, i1 %c0) nounwind {
entry:
  br i1 %c0, label %E1, label %E2
E1:
  %v1 = load volatile i32, ptr %flag, align 4
  %t1 = icmp eq i32 %v1, 0
  br i1 %t1, label %E2, label %X
E2:
  %v2 = load volatile i32, ptr %flag, align 4
  br label %X
X:
  ret void
}

; Polls the flag by calling itself.
define internal void @poll_self(ptr %flag) nounwind {
entry:
  %v = load volatile i32, ptr %flag, align 4
  %t = icmp eq i32 %v, 0
  br i1 %t, label %again, label %done
again:
  musttail call void @poll_self(ptr %flag)
  ret void
done:
  ret void
}

; Polls the flag by mutual recursion.
define internal void @poll_a(ptr %flag) nounwind {
entry:
  %v = load volatile i32, ptr %flag, align 4
  %t = icmp eq i32 %v, 0
  br i1 %t, label %again, label %done
again:
  musttail call void @poll_b(ptr %flag)
  ret void
done:
  ret void
}
define internal void @poll_b(ptr %flag) nounwind {
entry:
  %v = load volatile i32, ptr %flag, align 4
  %t = icmp eq i32 %v, 0
  br i1 %t, label %again, label %done
again:
  musttail call void @poll_a(ptr %flag)
  ret void
done:
  ret void
}

; A callee that calls another loop-free callee: a chain, not a cycle.
define internal void @chain(ptr %flag, i1 %c0) nounwind {
  call void @check_twice(ptr %flag, i1 %c0)
  ret void
}

; nosync by attribute, so its call through a pointer does not make it
; synchronizing; that callee may still never return.
define internal void @through_pointer(ptr %fn) nounwind nosync {
  call void %fn()
  ret void
}
define internal void @direct(ptr %flag) nounwind nosync {
  %v = load volatile i32, ptr %flag, align 4
  ret void
}

; CHECK-LABEL: @across_two_entries
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NEXT:    store i32 1, ptr %p
define void @across_two_entries(ptr %p, ptr %flag, i1 %c0) nounwind sanitize_thread {
  store i32 1, ptr %p, align 8
  call void @spin_two_entries(ptr %flag, i1 %c0)
  store i64 2, ptr %p, align 8
  ret void
}

; Positive twin: no cycle in the callee.
; CHECK-LABEL: @across_no_cycle
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         store i32 1, ptr %p
; CHECK:         call void @__tsan_write8_keep(ptr %p)
; CHECK-NEXT:    store i64 2, ptr %p
define void @across_no_cycle(ptr %p, ptr %flag, i1 %c0) nounwind sanitize_thread {
  store i32 1, ptr %p, align 8
  call void @check_twice(ptr %flag, i1 %c0)
  store i64 2, ptr %p, align 8
  ret void
}

; CHECK-LABEL: @across_self_recursion
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NEXT:    store i32 1, ptr %p
define void @across_self_recursion(ptr %p, ptr %flag) nounwind sanitize_thread {
  store i32 1, ptr %p, align 8
  call void @poll_self(ptr %flag)
  store i64 2, ptr %p, align 8
  ret void
}

; CHECK-LABEL: @across_mutual_recursion
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NEXT:    store i32 1, ptr %p
define void @across_mutual_recursion(ptr %p, ptr %flag) nounwind sanitize_thread {
  store i32 1, ptr %p, align 8
  call void @poll_a(ptr %flag)
  store i64 2, ptr %p, align 8
  ret void
}

; Positive twin: a call chain without recursion.
; CHECK-LABEL: @across_chain
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         store i32 1, ptr %p
; CHECK:         call void @__tsan_write8_keep(ptr %p)
; CHECK-NEXT:    store i64 2, ptr %p
define void @across_chain(ptr %p, ptr %flag, i1 %c0) nounwind sanitize_thread {
  store i32 1, ptr %p, align 8
  call void @chain(ptr %flag, i1 %c0)
  store i64 2, ptr %p, align 8
  ret void
}

; CHECK-LABEL: @across_call_through_pointer
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NEXT:    store i32 1, ptr %p
define void @across_call_through_pointer(ptr %p, ptr %fn) nounwind sanitize_thread {
  store i32 1, ptr %p, align 8
  call void @through_pointer(ptr %fn)
  store i64 2, ptr %p, align 8
  ret void
}

; Positive twin: the same nosync callee without the call through a pointer.
; CHECK-LABEL: @across_nosync_direct
; CHECK-NOT:     call void @__tsan_write4
; CHECK:         store i32 1, ptr %p
; CHECK:         call void @__tsan_write8_keep(ptr %p)
; CHECK-NEXT:    store i64 2, ptr %p
define void @across_nosync_direct(ptr %p, ptr %flag) nounwind sanitize_thread {
  store i32 1, ptr %p, align 8
  call void @direct(ptr %flag)
  store i64 2, ptr %p, align 8
  ret void
}
