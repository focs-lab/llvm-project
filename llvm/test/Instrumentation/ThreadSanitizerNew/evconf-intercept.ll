; -tsan-evconf-intercept: with -tsan-evconf-spec, a call to the C library's
; memchr or strlen whose pointer comes only from an owner-buffer field
; (conn.rbuf at 168, rcurr at 176), or to bcmp or memcmp with at least one such
; pointer, is checked by its interceptor only while the guard says a hand-off
; path may be active; otherwise it runs with the interceptors toggled off, and
; an uncovered side of bcmp or memcmp is checked first as a read range of n
; bytes. The call's value is a phi of the two calls. Cases:
;   memchr_covered, strlen_covered   guarded
;   bcmp_one_side, memcmp_first      the uncovered side (%k) keeps its range
;   bcmp_both                        both sides covered: no range
;   memchr_uncovered, bcmp_neither   no covered pointer: as before
;   memchr_maythrow                  a call that may unwind: as before
;   use_defined (defines.ll)         the program defines memchr itself (whole
;                                    program): its call stays as before
; Without the flag, the spec, or a known program (the toggle's own condition,
; here -tsan-ea-toggle-without-summary), nothing changes.

; RUN: rm -rf %t && split-file %s %t && mkdir -p %t/s
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-intercept -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-intercept -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-intercept -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/defines.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-intercept -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=DEF

; ON-LABEL: define ptr @memchr_covered(
; ON:       {{%[0-9]+}} = call ptr @memchr(ptr %rb, i32 10, i64 %n)
; ON-NOT:   !tsan.evconf
; ON:       %tsan.interceptors.off =
; ON:       call ptr @memchr(ptr %rb, i32 10, i64 %n){{.*}}, !tsan.evconf
; ON:       %tsan.interceptors.on =
; ON:       %r = phi ptr
; ON:       ret ptr %r
; OFF-LABEL: define ptr @memchr_covered(
; OFF-NOT:   tsan.interceptors
; OFF:       %r = call ptr @memchr(ptr %rb, i32 10, i64 %n)
; OFF-NOT:   tsan.interceptors
; OFF:       ret ptr %r

; ON-LABEL: define i64 @strlen_covered(
; ON:       %tsan.interceptors.off =
; ON:       call i64 @strlen(ptr %rc){{.*}}, !tsan.evconf
; ON:       %l = phi i64
; OFF-LABEL: define i64 @strlen_covered(
; OFF-NOT:   tsan.interceptors
; OFF:       ret i64 %l

; ON-LABEL: define i32 @bcmp_one_side(
; ON:       call i32 @bcmp(ptr %rb, ptr %k, i64 %n)
; ON:       call void @__tsan_read_range(ptr %k, i64 %n)
; ON:       %tsan.interceptors.off =
; ON:       call i32 @bcmp(ptr %rb, ptr %k, i64 %n){{.*}}, !tsan.evconf
; ON:       %x = phi i32
; OFF-LABEL: define i32 @bcmp_one_side(
; OFF-NOT:   tsan.interceptors
; OFF:       ret i32 %x

; ON-LABEL: define i32 @memcmp_first(
; ON:       call void @__tsan_read_range(ptr %k, i64 %n)
; ON:       %tsan.interceptors.off =
; ON:       call i32 @memcmp(ptr %k, ptr %rb, i64 %n){{.*}}, !tsan.evconf

; ON-LABEL: define i32 @bcmp_both(
; ON-NOT:   __tsan_read_range
; ON:       %tsan.interceptors.off =
; ON:       call i32 @bcmp(ptr %rb, ptr %rc, i64 %n){{.*}}, !tsan.evconf

; CHECK-LABEL: define ptr @memchr_uncovered(
; CHECK-NOT:   tsan.interceptors
; CHECK-NOT:   tsan.evconf
; CHECK:       ret ptr

; CHECK-LABEL: define i32 @bcmp_neither(
; CHECK-NOT:   tsan.interceptors
; CHECK-NOT:   tsan.evconf
; CHECK:       ret i32

; CHECK-LABEL: define ptr @memchr_maythrow(
; CHECK-NOT:   tsan.interceptors
; CHECK-NOT:   tsan.evconf
; CHECK:       ret ptr

; DEF-LABEL: define ptr @use_defined(
; DEF-NOT:   tsan.interceptors
; DEF-NOT:   tsan.evconf
; DEF:       ret ptr

;--- spec.txt
# memcached-shaped spec
struct conn
field 168
field 176
guard-zero settings 228 4
guard-null ext_storage
latch logger_add_watcher

;--- main.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@settings = global [256 x i8] zeroinitializer
@ext_storage = global ptr null
@__tsan_evconf_latch = weak global i32 0, align 4

declare ptr @memchr(ptr, i32, i64)
declare i64 @strlen(ptr)
declare i32 @bcmp(ptr, ptr, i64)
declare i32 @memcmp(ptr, ptr, i64)
declare void @logger_add_watcher()

define ptr @memchr_covered(ptr %c, i64 %n) nounwind sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %r = call ptr @memchr(ptr %rb, i32 10, i64 %n) #0
  ret ptr %r
}

define i64 @strlen_covered(ptr %c) nounwind sanitize_thread {
  %rcp = getelementptr inbounds i8, ptr %c, i64 176
  %rc = load ptr, ptr %rcp, align 8, !tbaa !5
  %l = call i64 @strlen(ptr %rc) #0
  ret i64 %l
}

define i32 @bcmp_one_side(ptr %c, ptr %k, i64 %n) nounwind sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %x = call i32 @bcmp(ptr %rb, ptr %k, i64 %n) #0
  ret i32 %x
}

define i32 @memcmp_first(ptr %c, ptr %k, i64 %n) nounwind sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %x = call i32 @memcmp(ptr %k, ptr %rb, i64 %n) #0
  ret i32 %x
}

define i32 @bcmp_both(ptr %c, i64 %n) nounwind sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %rcp = getelementptr inbounds i8, ptr %c, i64 176
  %rc = load ptr, ptr %rcp, align 8, !tbaa !5
  %x = call i32 @bcmp(ptr %rb, ptr %rc, i64 %n) #0
  ret i32 %x
}

define ptr @memchr_uncovered(ptr %p, i64 %n) nounwind sanitize_thread {
  %r = call ptr @memchr(ptr %p, i32 10, i64 %n) #0
  ret ptr %r
}

define i32 @bcmp_neither(ptr %p, ptr %k, i64 %n) nounwind sanitize_thread {
  %x = call i32 @bcmp(ptr %p, ptr %k, i64 %n) #0
  ret i32 %x
}

define ptr @memchr_maythrow(ptr %c, i64 %n) nounwind sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %r = call ptr @memchr(ptr %rb, i32 10, i64 %n)
  ret ptr %r
}

attributes #0 = { nounwind }

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168, !2, i64 176}
!4 = !{!3, !2, i64 168}
!5 = !{!3, !2, i64 176}

;--- ext.txt
# tsan-external-symbols v1

;--- defines.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@settings = global [256 x i8] zeroinitializer
@ext_storage = global ptr null
@__tsan_evconf_latch = weak global i32 0, align 4

declare void @logger_add_watcher()

define ptr @memchr(ptr %s, i32 %c, i64 %n) nounwind {
  ret ptr %s
}

define ptr @use_defined(ptr %conn, i64 %n) nounwind sanitize_thread {
  %rb = load ptr, ptr %conn, align 8, !tbaa !4
  %r = call ptr @memchr(ptr %rb, i32 10, i64 %n) #0
  ret ptr %r
}

attributes #0 = { nounwind }

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168, !2, i64 176}
!4 = !{!3, !2, i64 168}
