; -tsan-ea-contents-escape: publishing a value loaded out of an object publishes
; what the object holds, not the object. Each case has its twin:
;   @pos       leaf publishes tokens[0]'s value: tokens stays local (with the
;              flag), its checks go; without the flag it escapes as before.
;   @neg_addr  leaf_addr publishes tokens itself: checked in both.
;   @neg_self  n holds its own address and leaf publishes what n holds, which
;              is n: checked in both.
;   @neg_held  the slot holds &l: l escapes (checked in both), the slot does
;              not (with the flag).
;   @two_level the callee passes its argument on to leaf: the contents escape
;              reaches the caller through two summaries; l escapes, s does not.
;   @bytes     leaf_bytes copies the bytes of what the slot holds into a global
;              (a pointer copied byte by byte): l escapes in both.
;   @edge2     leaf_mode stores a byte read through the loaded pointer into
;              another argument: the slot stays local (with the flag).
;   @late      a pointer stored into the slot after what it holds escaped
;              escapes too: l2 checked in both.
; The callees read through their argument: leaf keeps its check (neg_self
; passes it an object that escapes), leaf_mode drops it with the flag (edge2
; passes only tokens).

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape=false -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -S | FileCheck %s --check-prefixes=CHECK,ON

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g_bytes = global [8 x i8] zeroinitializer

declare void @publish(ptr)

; CHECK-LABEL: define internal void @leaf(
; CHECK:       call void @__tsan_read8(ptr %slot)
define internal void @leaf(ptr %slot) sanitize_thread {
  %v = load ptr, ptr %slot, align 8
  call void @publish(ptr %v)
  ret void
}

define internal void @leaf_addr(ptr %slot) sanitize_thread {
  call void @publish(ptr %slot)
  ret void
}

define internal void @leaf_bytes(ptr %slot) sanitize_thread {
  %b0 = load i8, ptr %slot, align 1
  store i8 %b0, ptr @g_bytes, align 1
  ret void
}

; CHECK-LABEL: define internal void @leaf_mode(
; OFF:         call void @__tsan_read8(ptr %slot)
; ON-NOT:      call void @__tsan_read8(ptr %slot)
; CHECK:       call void @__tsan_write1(ptr %of)
define internal void @leaf_mode(ptr %slot, ptr %of) sanitize_thread {
  %v = load ptr, ptr %slot, align 8
  %b = load i8, ptr %v, align 1
  store i8 %b, ptr %of, align 1
  ret void
}

define internal void @mid(ptr %q) sanitize_thread {
  call void @leaf(ptr %q)
  ret void
}

; CHECK-LABEL: define void @pos(
; OFF:         call void @__tsan_write8(ptr %tokens)
; ON-NOT:      call void @__tsan_write8(ptr %tokens)
; CHECK:       ret void
define void @pos(ptr %buf) sanitize_thread {
  %tokens = alloca [4 x ptr], align 16
  call void @leaf(ptr %tokens)
  store ptr %buf, ptr %tokens, align 16
  ret void
}

; CHECK-LABEL: define void @neg_addr(
; CHECK:       call void @__tsan_write8(ptr %tokens)
; CHECK:       ret void
define void @neg_addr(ptr %buf) sanitize_thread {
  %tokens = alloca [4 x ptr], align 16
  call void @leaf_addr(ptr %tokens)
  store ptr %buf, ptr %tokens, align 16
  ret void
}

; CHECK-LABEL: define void @neg_self(
; CHECK:       call void @__tsan_write4(ptr %n)
; CHECK:       ret void
define void @neg_self() sanitize_thread {
  %n = alloca ptr, align 8
  store ptr %n, ptr %n, align 8
  call void @leaf(ptr %n)
  store i32 1, ptr %n, align 8
  ret void
}

; CHECK-LABEL: define void @neg_held(
; CHECK:       call void @__tsan_write4(ptr %l)
; OFF:         call void @__tsan_write8(ptr %s)
; ON-NOT:      call void @__tsan_write8(ptr %s)
; CHECK:       ret void
define void @neg_held() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @leaf(ptr %s)
  store i32 1, ptr %l, align 4
  store ptr null, ptr %s, align 8
  ret void
}

; CHECK-LABEL: define void @two_level(
; CHECK:       call void @__tsan_write4(ptr %l)
; OFF:         call void @__tsan_write8(ptr %s)
; ON-NOT:      call void @__tsan_write8(ptr %s)
; CHECK:       ret void
define void @two_level() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @mid(ptr %s)
  store i32 1, ptr %l, align 4
  store ptr null, ptr %s, align 8
  ret void
}

; CHECK-LABEL: define void @bytes(
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK:       ret void
define void @bytes() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @leaf_bytes(ptr %s)
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @edge2(
; OFF:         call void @__tsan_write8(ptr %tokens)
; ON-NOT:      call void @__tsan_write8(ptr %tokens)
; CHECK:       ret void
define void @edge2(ptr %buf, ptr %of) sanitize_thread {
  %tokens = alloca [4 x ptr], align 16
  store ptr %buf, ptr %tokens, align 16
  call void @leaf_mode(ptr %tokens, ptr %of)
  store ptr %buf, ptr %tokens, align 16
  ret void
}

; CHECK-LABEL: define void @late(
; CHECK:       call void @__tsan_write4(ptr %l2)
; CHECK:       ret void
define void @late() sanitize_thread {
  %l1 = alloca i32, align 4
  %l2 = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l1, ptr %s, align 8
  call void @leaf(ptr %s)
  store ptr %l2, ptr %s, align 8
  store i32 1, ptr %l2, align 4
  ret void
}
