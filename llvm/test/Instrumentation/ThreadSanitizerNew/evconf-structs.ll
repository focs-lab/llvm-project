; -tsan-evconf-spec with several structs: each "field" line belongs to the
; struct line above it, and an anonymous struct (empty TBAA name) is named by
; member lines: the exact list of its members' offsets and TBAA type names.
; Each covered case has a twin that differs in one thing and keeps its
; unconditional check:
;   conn_field / conn_other     conn at 168 (listed); conn at 0 (not listed)
;   resp_next / resp_unlisted   _mc_resp at 8 (listed under _mc_resp); at 168,
;                               an offset listed only under conn
;   anon_field / anon_shape     the anonymous struct {0, 8, 16} at 16; an
;                               anonymous struct {0, 16, 24} at 16
;   anon_types                  the offsets {0, 8, 16}, but a long at 8
;   anon_named                  a named struct with that shape, at 16
;   resp_chain                  a phi of conn.resp and _mc_resp.next
; A field line before any struct line is rejected, and so are the
; offsets-only form of struct-anon and a member line under a named struct.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -S | FileCheck %s
; RUN: not opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/bad.txt -disable-output 2>&1 | FileCheck %s --check-prefix=BAD

; RUN: not opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/bad2.txt -disable-output 2>&1 | FileCheck %s --check-prefix=BAD2
; RUN: not opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/bad3.txt -disable-output 2>&1 | FileCheck %s --check-prefix=BAD3

; BAD: -tsan-evconf-spec: bad line: field 168
; BAD2: -tsan-evconf-spec: bad line: struct-anon 0 8 16
; BAD3: -tsan-evconf-spec: bad line: member 0 any pointer

; CHECK-LABEL: define void @conn_field(
; CHECK:       __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)
; CHECK-LABEL: define void @conn_other(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)

; CHECK-LABEL: define void @resp_next(
; CHECK:       __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)
; CHECK-LABEL: define void @resp_unlisted(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)

; CHECK-LABEL: define void @anon_field(
; CHECK:       __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)
; CHECK-LABEL: define void @anon_shape(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)
; CHECK-LABEL: define void @anon_types(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)
; CHECK-LABEL: define void @anon_named(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)

; CHECK-LABEL: define void @resp_chain(
; CHECK:       __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %r)

;--- spec.txt
struct conn
field 168
struct _mc_resp
field 8
struct-anon
member 0 any pointer
member 8 any pointer
member 16 any pointer
field 16
guard-null ext_storage
latch logger_add_watcher

;--- bad.txt
field 168
struct conn
latch logger_add_watcher

;--- bad2.txt
struct conn
field 168
struct-anon 0 8 16
field 16
latch logger_add_watcher

;--- bad3.txt
struct conn
member 0 any pointer
field 168
latch logger_add_watcher

;--- main.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@ext_storage = global ptr null

define void @conn_field(ptr %c) sanitize_thread {
  %p = load ptr, ptr %c, align 8, !tbaa !11
  %b = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @conn_other(ptr %c) sanitize_thread {
  %p = load ptr, ptr %c, align 8, !tbaa !12
  %b = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @resp_next(ptr %r) sanitize_thread {
  %p = load ptr, ptr %r, align 8, !tbaa !21
  %b = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @resp_unlisted(ptr %r) sanitize_thread {
  %p = load ptr, ptr %r, align 8, !tbaa !22
  %b = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @anon_field(ptr %t) sanitize_thread {
  %p = load ptr, ptr %t, align 8, !tbaa !31
  %b = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @anon_shape(ptr %t) sanitize_thread {
  %p = load ptr, ptr %t, align 8, !tbaa !41
  %b = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @anon_types(ptr %t) sanitize_thread {
  %p = load ptr, ptr %t, align 8, !tbaa !61
  %b = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @anon_named(ptr %t) sanitize_thread {
  %p = load ptr, ptr %t, align 8, !tbaa !51
  %b = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @resp_chain(ptr %c) sanitize_thread {
entry:
  %h = load ptr, ptr %c, align 8, !tbaa !11
  br label %loop
loop:
  %r = phi ptr [ %h, %entry ], [ %n, %loop ]
  %b = load i8, ptr %r, align 1, !tbaa !5
  %n = load ptr, ptr %r, align 8, !tbaa !21
  %z = icmp eq ptr %n, null
  br i1 %z, label %exit, label %loop
exit:
  ret void
}

define void @logger_add_watcher() sanitize_thread {
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!5 = !{!1, !1, i64 0}
!10 = !{!"conn", !2, i64 0, !2, i64 168}
!11 = !{!10, !2, i64 168}
!12 = !{!10, !2, i64 0}
!20 = !{!"_mc_resp", !2, i64 0, !2, i64 8, !2, i64 168}
!21 = !{!20, !2, i64 8}
!22 = !{!20, !2, i64 168}
!30 = !{!"", !2, i64 0, !2, i64 8, !2, i64 16}
!31 = !{!30, !2, i64 16}
!40 = !{!"", !2, i64 0, !2, i64 16, !2, i64 24}
!41 = !{!40, !2, i64 16}
!50 = !{!"other", !2, i64 0, !2, i64 8, !2, i64 16}
!51 = !{!50, !2, i64 16}
!3 = !{!"long", !1, i64 0}
!60 = !{!"", !2, i64 0, !3, i64 8, !2, i64 16}
!61 = !{!60, !2, i64 16}
