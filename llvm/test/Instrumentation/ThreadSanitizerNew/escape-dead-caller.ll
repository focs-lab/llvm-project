; The top-down pass takes a callee's argument status from all of its call
; sites, and asks each caller's escape info about the object passed. The
; bottom-up pass builds that info only for functions the call graph reaches
; from its external node. An internal function nothing calls -- which GlobalDCE
; deletes only after this pass, so the pass still sees it -- has none, and the
; lookup asserted (MySQL's protobuf descriptor.cc, 26 Sep). A caller without
; escape info is now no evidence: the argument escapes.
;
; @dead_nocap passes an alloca that capture tracking calls uncaptured, to a
; callee that writes through it: the case EA-P1's fix exposed, since the
; capture shortcut now answers only for a callee that only reads. @dead_cap
; passes one that is captured, which reached the lookup before as well.
; @callee_twin has only a live caller, whose object stays local: its write is
; still elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s
; RUN: opt < %s -passes='print<escape-analysis-global>' -disable-output 2>&1 | FileCheck %s --check-prefix=PRINT

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global ptr null, align 8

; CHECK-LABEL: define internal void @callee_nocap(
; CHECK:       call void @__tsan_write4(ptr %p)
; CHECK-NEXT:  store i32 1, ptr %p, align 4
define internal void @callee_nocap(ptr nocapture %p) sanitize_thread {
  store i32 1, ptr %p, align 4
  ret void
}

; CHECK-LABEL: define internal void @callee_cap(
; CHECK:       call void @__tsan_write4(ptr %p)
; CHECK-NEXT:  store i32 2, ptr %p, align 4
define internal void @callee_cap(ptr %p) sanitize_thread {
  store i32 2, ptr %p, align 4
  ret void
}

; CHECK-LABEL: define internal void @callee_twin(
; CHECK-NOT:   call void @__tsan_write4
; CHECK:       store i32 3, ptr %p, align 4
; CHECK-NOT:   call void @__tsan_write4
; CHECK:       ret void
define internal void @callee_twin(ptr nocapture %p) sanitize_thread {
  store i32 3, ptr %p, align 4
  ret void
}

define internal void @dead_nocap() sanitize_thread {
  %a = alloca i32, align 4
  call void @callee_nocap(ptr %a)
  ret void
}

define internal void @dead_cap() sanitize_thread {
  %a = alloca i32, align 4
  call void @callee_cap(ptr %a)
  ret void
}

define void @live() sanitize_thread {
  %b = alloca i32, align 4
  %c = alloca i32, align 4
  %d = alloca i32, align 4
  call void @callee_nocap(ptr %b)
  call void @callee_cap(ptr %c)
  call void @callee_twin(ptr %d)
  ret void
}

; PRINT: Printing analysis 'Escape Analysis' for function 'dead_nocap':
; PRINT-NEXT: (not reached by the call graph: everything escapes)
