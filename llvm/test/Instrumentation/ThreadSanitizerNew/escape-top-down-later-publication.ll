; Shape 33: the top-down argument check asked for the caller's escape state
; only at the block holding the call. The caller publishes x by a plain store
; in a LATER block, so at the call x was still local, and the callee's write
; through its argument was elided -- while a thread that picked x up from the
; published pointer wrote it with nothing ordering the two. The caller's
; answer for the object anywhere in the caller is what counts.
;
; @later: x is published after the call; helper_later's write stays.
; @loaded_later: the argument is loaded from a local slot holding &x, and x is
; published after the call; helper_loaded's write stays.
; @never (positive twin): x is never published; helper_never's write is elided.
; @captured_local (positive twin): x's address is stored into another local, so
; the capture-tracking shortcut does not apply, but x never escapes;
; helper_cap's write is elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global ptr null, align 8

define internal void @helper_later(ptr nocapture %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}
define internal void @helper_never(ptr nocapture %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}

define internal void @helper_loaded(ptr nocapture %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}
define internal void @helper_cap(ptr nocapture %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}

define void @loaded_later(i1 %c) sanitize_thread {
entry:
  %x = alloca i32, align 4
  %slot = alloca ptr, align 8
  store ptr %x, ptr %slot, align 8
  %p = load ptr, ptr %slot, align 8
  call void @helper_loaded(ptr nocapture %p)
  br i1 %c, label %pub, label %done
pub:
  store ptr %x, ptr @g, align 8
  br label %done
done:
  ret void
}

define void @captured_local() sanitize_thread {
  %x = alloca i32, align 4
  %keep = alloca ptr, align 8
  store ptr %x, ptr %keep, align 8
  call void @helper_cap(ptr nocapture %x)
  ret void
}

define void @later(i1 %c) sanitize_thread {
entry:
  %x = alloca i32, align 4
  call void @helper_later(ptr nocapture %x)
  br i1 %c, label %pub, label %done
pub:
  store ptr %x, ptr @g, align 8
  br label %done
done:
  ret void
}

define void @never() sanitize_thread {
  %x = alloca i32, align 4
  call void @helper_never(ptr nocapture %x)
  ret void
}

; CHECK-LABEL: define internal void @helper_later(
; CHECK: call void @__tsan_write4(ptr %p)
; CHECK-LABEL: define internal void @helper_never(
; CHECK-NOT: call void @__tsan_write4
; CHECK: ret void
; CHECK-LABEL: define internal void @helper_loaded(
; CHECK: call void @__tsan_write4(ptr %p)
; CHECK-LABEL: define internal void @helper_cap(
; CHECK-NOT: call void @__tsan_write4
; CHECK: ret void
