; A definition the linker may replace (weak, linkonce without ODR) says
; nothing about the code that runs, so a call to it synchronizes as far as
; the instrumentation knows (shape 40). The sync-free summary skipped calls
; within the callee's own call-graph cycle before asking, so a weak member of
; a recursive cycle went unasked, and dominance crossed a call into the cycle
; (shape 44). At -O2 the optimizer also infers nosync and memory(none) for
; such a cycle, weak member included, and those attributes rest on the weak
; body just the same: they are not trusted either (@g3, @h3 below, as the
; optimizer leaves them).

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -S | FileCheck %s
; The directional summary has its own loop over the cycle, with the same
; guard; with and without the judging of declarations it feeds on.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-sfi-directional -S | FileCheck %s
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-sfi-judge-calls -tsan-sfi-directional -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0, align 4

; g and the weak h call each other.
define void @g(i32 %n) {
  call void @h(i32 %n)
  ret void
}
define weak void @h(i32 %n) {
  %c = icmp sgt i32 %n, 0
  br i1 %c, label %more, label %done
more:
  %n1 = sub i32 %n, 1
  call void @g(i32 %n1)
  br label %done
done:
  ret void
}

; The same pair with a strong h.
define void @g2(i32 %n) {
  call void @h2(i32 %n)
  ret void
}
define void @h2(i32 %n) {
  %c = icmp sgt i32 %n, 0
  br i1 %c, label %more, label %done
more:
  %n1 = sub i32 %n, 1
  call void @g2(i32 %n1)
  br label %done
done:
  ret void
}

; CHECK-LABEL: @across_weak_member(
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 1, ptr @x
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 2, ptr @x
define void @across_weak_member() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @g(i32 1)
  store i32 2, ptr @x, align 4
  ret void
}

; Positive twin: every member of the cycle is what runs.
; CHECK-LABEL: @across_strong_members(
; CHECK:         call void @__tsan_write4_keep(ptr @x)
; CHECK-NEXT:    store i32 1, ptr @x
; CHECK-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         store i32 2, ptr @x
; CHECK:         ret void
define void @across_strong_members() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @g2(i32 1)
  store i32 2, ptr @x, align 4
  ret void
}

; The pair of @g and @h with the attributes -O2 infers for them.
define void @g3(i32 %n) #0 {
  call void @h3(i32 %n)
  ret void
}
define weak void @h3(i32 %n) #0 {
  %c = icmp sgt i32 %n, 0
  br i1 %c, label %more, label %done
more:
  %n1 = sub i32 %n, 1
  call void @g3(i32 %n1)
  br label %done
done:
  ret void
}
; And a chain without a cycle: an attributed caller of a weak callee.
define void @g4() #1 {
  call void @h4()
  ret void
}
define weak void @h4() #1 {
  ret void
}
; The same chain with a strong callee.
define void @g5() #1 {
  call void @h5()
  ret void
}
define void @h5() #1 {
  ret void
}
attributes #0 = { nofree noinline nosync nounwind memory(none) }
attributes #1 = { nofree noinline nosync nounwind willreturn memory(none) }

; CHECK-LABEL: @across_attributed_weak_member(
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 1, ptr @x
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 2, ptr @x
define void @across_attributed_weak_member() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @g3(i32 1)
  store i32 2, ptr @x, align 4
  ret void
}

; CHECK-LABEL: @across_attributed_weak_callee(
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 1, ptr @x
; CHECK:         call void @__tsan_write4(ptr @x)
; CHECK-NEXT:    store i32 2, ptr @x
define void @across_attributed_weak_callee() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @g4()
  store i32 2, ptr @x, align 4
  ret void
}

; Positive twin: the attributed chain with a strong callee.
; CHECK-LABEL: @across_attributed_strong_callee(
; CHECK:         call void @__tsan_write4_keep(ptr @x)
; CHECK-NEXT:    store i32 1, ptr @x
; CHECK-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
; CHECK:         store i32 2, ptr @x
; CHECK:         ret void
define void @across_attributed_strong_callee() sanitize_thread {
  store i32 1, ptr @x, align 4
  call void @g5()
  store i32 2, ptr @x, align 4
  ret void
}
