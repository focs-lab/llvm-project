; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -S | FileCheck %s

; An access of 3, 5, 6 or 7 bytes has no runtime entry point, so TSan gives it
; no call and it checks nothing: it can cover nothing either. Each test that
; keeps the narrower access differs from its positive twin only in the width of
; the would-be cover. (Soundness shape 27.)

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; A 3-byte store dominating a 2-byte store: the 2-byte store keeps its call.
define void @i24_dominates_i16(ptr %p) sanitize_thread {
; CHECK-LABEL: @i24_dominates_i16
; CHECK-NOT:     call void @__tsan_write
; CHECK:         store i24 7, ptr %p
; CHECK-NEXT:    call void @__tsan_write2(ptr %p)
; CHECK-NEXT:    store i16 1, ptr %p
  store i24 7, ptr %p, align 8
  store i16 1, ptr %p, align 8
  ret void
}

; Positive twin: a 4-byte store covers the 2-byte one.
define void @i32_dominates_i16(ptr %p) sanitize_thread {
; CHECK-LABEL: @i32_dominates_i16
; CHECK:         call void @__tsan_write4_keep(ptr %p)
; CHECK-NEXT:    store i32 7, ptr %p
; CHECK-NOT:     call void @__tsan_write
; CHECK:         ret void
  store i32 7, ptr %p, align 8
  store i16 1, ptr %p, align 8
  ret void
}

; A 6-byte store dominating a 4-byte load.
define i32 @i48_dominates_i32(ptr %p) sanitize_thread {
; CHECK-LABEL: @i48_dominates_i32
; CHECK:         store i48 7, ptr %p
; CHECK-NEXT:    call void @__tsan_read4(ptr %p)
  store i48 7, ptr %p, align 8
  %v = load i32, ptr %p, align 8
  ret i32 %v
}

; Post-dominance: a 2-byte store followed by a 3-byte store keeps its call.
define void @i16_postdominated_by_i24(ptr %p) sanitize_thread {
; CHECK-LABEL: @i16_postdominated_by_i24
; CHECK:         call void @__tsan_write2(ptr %p)
; CHECK-NEXT:    store i16 1, ptr %p
  store i16 1, ptr %p, align 8
  store i24 7, ptr %p, align 8
  ret void
}

; Positive twin: followed by a 4-byte store, the 2-byte one is covered.
define void @i16_postdominated_by_i32(ptr %p) sanitize_thread {
; CHECK-LABEL: @i16_postdominated_by_i32
; CHECK-NOT:     call void @__tsan_write2
; CHECK:         call void @__tsan_write4_keep(ptr %p)
; CHECK-NEXT:    store i32 7, ptr %p
  store i16 1, ptr %p, align 8
  store i32 7, ptr %p, align 8
  ret void
}
