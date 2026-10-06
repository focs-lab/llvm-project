; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -S | FileCheck %s

; __tsan_vptr_update checks only when the stored value differs from what
; memory already holds, so a vtable-pointer store may check nothing and must
; not cover another access. (Soundness shape 28.)

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@vtD = external global ptr
@vtB = external global ptr

; An inlined destructor chain: ~Derived stores vtD (already there, no check),
; ~Base stores vtB (a change, the one check). Both updates stay.
define void @dtor_chain(ptr %this) sanitize_thread {
; CHECK-LABEL: @dtor_chain
; CHECK:         call void @__tsan_vptr_update(ptr %this, ptr @vtD)
; CHECK:         call void @__tsan_vptr_update(ptr %this, ptr @vtB)
  store ptr @vtD, ptr %this, align 8, !tbaa !0
  store ptr @vtB, ptr %this, align 8, !tbaa !0
  ret void
}

; A vtable-pointer store followed by an ordinary load of the same slot: the
; load keeps its check.
define ptr @vptr_store_then_load(ptr %this) sanitize_thread {
; CHECK-LABEL: @vptr_store_then_load
; CHECK:         call void @__tsan_vptr_update(ptr %this, ptr @vtD)
; CHECK:         call void @__tsan_read8(ptr %this)
  store ptr @vtD, ptr %this, align 8, !tbaa !0
  %v = load ptr, ptr %this, align 8
  ret ptr %v
}

; Positive twin of @dtor_chain without the vtable TBAA: two ordinary stores,
; and the first covers the second.
define void @plain_store_chain(ptr %this) sanitize_thread {
; CHECK-LABEL: @plain_store_chain
; CHECK:         call void @__tsan_write8_keep(ptr %this)
; CHECK-NEXT:    store ptr @vtD, ptr %this
; CHECK-NOT:     call void @__tsan_write8
; CHECK:         ret void
  store ptr @vtD, ptr %this, align 8
  store ptr @vtB, ptr %this, align 8
  ret void
}

; An ordinary store checks unconditionally, so it may still cover a later
; vtable-pointer store.
define void @plain_store_covers_vptr_store(ptr %this) sanitize_thread {
; CHECK-LABEL: @plain_store_covers_vptr_store
; CHECK:         call void @__tsan_write8_keep(ptr %this)
; CHECK-NOT:     call void @__tsan_vptr_update
; CHECK:         ret void
  store ptr @vtD, ptr %this, align 8
  store ptr @vtB, ptr %this, align 8, !tbaa !0
  ret void
}

!0 = !{!1, !1, i64 0}
!1 = !{!"vtable pointer", !2, i64 0}
!2 = !{!"Simple C++ TBAA"}
