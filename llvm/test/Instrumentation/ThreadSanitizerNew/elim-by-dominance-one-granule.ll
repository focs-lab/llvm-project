; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -S | FileCheck %s
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-dom -S | FileCheck %s --check-prefix=DOM
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis-postdom -S | FileCheck %s --check-prefix=POST

; The runtime checks a 16-byte or unaligned access one 8-byte shadow granule
; at a time and stops at the first granule that reports a race. A second
; access to the same bytes would have gone on to the next granule -- the report
; leaves the first one marked -- and found a race there that no other check
; sees. So an access that spans more than one granule neither covers nor is
; covered; accesses within one granule behave exactly as before.
; (Soundness shape 26.)

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; A 16-byte store and a 16-byte load of the same address: both stay.
define <2 x i64> @sixteen_bytes(ptr %p) sanitize_thread {
; CHECK-LABEL: @sixteen_bytes
; CHECK:         call void @__tsan_write16(ptr %p)
; CHECK:         call void @__tsan_read16(ptr %p)
; DOM-LABEL:   @sixteen_bytes
; DOM:           call void @__tsan_write16(ptr %p)
; DOM:           call void @__tsan_read16(ptr %p)
entry:
  store <2 x i64> <i64 7, i64 7>, ptr %p, align 16
  %v = load <2 x i64>, ptr %p, align 16
  ret <2 x i64> %v
}

; An 8-byte access that may straddle two granules (alignment 4): both stay.
define i64 @straddling_eight_bytes(ptr %p) sanitize_thread {
; CHECK-LABEL: @straddling_eight_bytes
; CHECK:         call void @__tsan_unaligned_write8(ptr %p)
; CHECK:         call void @__tsan_unaligned_read8(ptr %p)
entry:
  store i64 7, ptr %p, align 4
  %v = load i64, ptr %p, align 4
  ret i64 %v
}

; Post-dominance, mirror image: an 8-byte access covered by a later 16-byte one
; would leave the 16-byte check stopping at the first granule where the removed
; access's own report would have let it go on. Both stay.
define void @covered_by_later_sixteen_bytes(ptr %p) sanitize_thread {
; POST-LABEL: @covered_by_later_sixteen_bytes
; POST:          call void @__tsan_write8(ptr %p)
; POST:          call void @__tsan_write16(ptr %p)
entry:
  store i64 1, ptr %p, align 16
  store <2 x i64> <i64 7, i64 7>, ptr %p, align 16
  ret void
}

; Positive control for the first test, differing only in width: an aligned
; 8-byte store and load of the same address, one granule. The load is removed.
define i64 @eight_bytes(ptr %p) sanitize_thread {
; CHECK-LABEL: @eight_bytes
; CHECK:         call void @__tsan_write8_keep(ptr %p)
; CHECK-NOT:     call void @__tsan_read8
; CHECK:         ret i64
entry:
  store i64 7, ptr %p, align 8
  %v = load i64, ptr %p, align 8
  ret i64 %v
}

; Positive control for the second: a 4-byte access with alignment 4 cannot
; straddle. The load is removed.
define i32 @aligned_four_bytes(ptr %p) sanitize_thread {
; CHECK-LABEL: @aligned_four_bytes
; CHECK:         call void @__tsan_write4_keep(ptr %p)
; CHECK-NOT:     call void @__tsan_read4
; CHECK:         ret i32
entry:
  store i32 7, ptr %p, align 4
  %v = load i32, ptr %p, align 4
  ret i32 %v
}
