; A range defers a loop's checks to its exit and a merged check runs its
; group's checks at the leader; no runtime entry may lie in between, since every
; entry delivers pending signals and a delivery acquires. A relaxed atomic and a
; fence are lowered to runtime entries. -tsan-de-relaxed-atomic-nosync and
; -tsan-de-fence-nosync let dominance cross them; they must not let a range or
; a merge do so (audit A38, F8). So both runs of opt give the same ranges and
; merges: @loop and @merge are ranged and merged, their twins with a relaxed
; load or a fence in the window are not.
; The flags are live in the first run: the second store of @dom_relaxed is
; covered across the relaxed load (FLAGS), and is not without the flags
; (NOFLAGS).

; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-loop-ranges -tsan-de-merge -tsan-de-relaxed-atomic-nosync -tsan-de-fence-nosync -S | FileCheck %s --check-prefixes=CHECK,FLAGS
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-loop-ranges -tsan-de-merge -S | FileCheck %s --check-prefixes=CHECK,NOFLAGS

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; CHECK-LABEL: define void @loop(
; CHECK-NOT:     call void @__tsan_write4(
; CHECK:         call void @__tsan_write_range_all(
define void @loop(ptr %a, i64 %n) sanitize_thread {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %ph
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %inc, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 1, ptr %p, align 4
  %inc = add nuw nsw i64 %i, 1
  %c = icmp ult i64 %inc, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; CHECK-LABEL: define void @loop_relaxed(
; CHECK:         call void @__tsan_write4(
; CHECK-NOT:     call void @__tsan_write_range_all(
; CHECK:         ret void
define void @loop_relaxed(ptr %a, ptr %f, i64 %n) sanitize_thread {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %ph
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %inc, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 1, ptr %p, align 4
  %v = load atomic i32, ptr %f monotonic, align 4
  %inc = add nuw nsw i64 %i, 1
  %c = icmp ult i64 %inc, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; CHECK-LABEL: define void @loop_fence(
; CHECK:         call void @__tsan_write4(
; CHECK-NOT:     call void @__tsan_write_range_all(
; CHECK:         ret void
define void @loop_fence(ptr %a, i64 %n) sanitize_thread {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %ph
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %inc, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 1, ptr %p, align 4
  fence acquire
  %inc = add nuw nsw i64 %i, 1
  %c = icmp ult i64 %inc, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; CHECK-LABEL: define void @merge(
; CHECK:         call void @__tsan_write8_merged(ptr %p)
define void @merge(ptr %p) sanitize_thread {
  store i32 1, ptr %p, align 8
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 2, ptr %b, align 4
  ret void
}

; CHECK-LABEL: define void @merge_relaxed(
; CHECK-NOT:     _merged
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NOT:     _merged
; CHECK:         call void @__tsan_write4(ptr %b)
; CHECK:         ret void
define void @merge_relaxed(ptr %p, ptr %f) sanitize_thread {
  store i32 1, ptr %p, align 8
  %v = load atomic i32, ptr %f monotonic, align 4
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 2, ptr %b, align 4
  ret void
}

; CHECK-LABEL: define void @merge_fence(
; CHECK-NOT:     _merged
; CHECK:         call void @__tsan_write4(ptr %p)
; CHECK-NOT:     _merged
; CHECK:         call void @__tsan_write4(ptr %b)
; CHECK:         ret void
define void @merge_fence(ptr %p) sanitize_thread {
  store i32 1, ptr %p, align 8
  fence acquire
  %b = getelementptr inbounds i8, ptr %p, i64 4
  store i32 2, ptr %b, align 4
  ret void
}

; FLAGS-LABEL:   define void @dom_relaxed(
; FLAGS:           call void @__tsan_write4_keep(ptr %p)
; FLAGS-NOT:       call void @__tsan_write4{{(_keep)?}}(ptr %p)
; FLAGS:           ret void
; NOFLAGS-LABEL: define void @dom_relaxed(
; NOFLAGS:         call void @__tsan_write4(ptr %p)
; NOFLAGS:         call void @__tsan_write4(ptr %p)
; NOFLAGS:         ret void
define void @dom_relaxed(ptr %p, ptr %f) sanitize_thread {
  store i32 1, ptr %p, align 4
  %v = load atomic i32, ptr %f monotonic, align 4
  store i32 2, ptr %p, align 4
  ret void
}
