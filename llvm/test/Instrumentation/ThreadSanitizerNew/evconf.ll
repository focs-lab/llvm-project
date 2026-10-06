; -tsan-evconf-spec: an access whose address comes only from an owner-buffer
; field (TBAA base "conn", offsets 168 and 176) is checked only while the guard
; says a hand-off path may be active. Each covered case has a twin that differs
; in one thing and keeps its unconditional check:
;   direct / other_field   a load through conn.rbuf; through another field
;   rcurr / mixed_phi      conn.rcurr, GEP'd; a phi of rbuf and a global
;   via_param / param_mixed  an internal callee whose every call passes rbuf;
;                          one call passes a global instead
;   addr_taken             the same callee shape, address taken: not covered
;   memchr_el / memchr_other  memchr's result into rbuf; into another buffer
;   loop_hoist / loop_call  a call-free loop reads the guard in its preheader;
;                          a loop with a call reads it at the access
; The lend function's entry sets the latch (seq_cst), and without the spec
; nothing changes.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -tsan-evconf-spec=%t/spec.txt -S | FileCheck %s --check-prefix=DE
; RUN: not opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/bad.txt -disable-output 2>&1 | FileCheck %s --check-prefix=BAD

; BAD: -tsan-evconf-spec: needs struct, field and latch

; ON-LABEL: define void @direct(
; ON:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ON:       load i32, ptr getelementptr (i8, ptr @settings, i64 228)
; ON:       load ptr, ptr @ext_storage
; ON:       br i1
; ON:       call void @__tsan_read1(ptr %rb)
; ON:       load i8, ptr %rb, align 1, !tbaa !{{[0-9]+}}, !tsan.evconf
; OFF-LABEL: define void @direct(
; OFF-NOT:  __tsan_evconf_latch
; OFF:      call void @__tsan_read1(ptr %rb)

; CHECK-LABEL: define void @other_field(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %rb)

; ON-LABEL: define void @rcurr(
; ON:       __tsan_evconf_latch
; ON:       call void @__tsan_write1(ptr %q)

; CHECK-LABEL: define void @mixed_phi(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %p)

; ON-LABEL: define internal void @parse(
; ON:       __tsan_evconf_latch
; ON:       call void @__tsan_read1(ptr %cmd)

; CHECK-LABEL: define internal void @parse_mixed(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %cmd)

; CHECK-LABEL: define internal void @parse_taken(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_read1(ptr %cmd)

; ON-LABEL: define void @memchr_el(
; ON:       __tsan_evconf_latch
; ON:       call void @__tsan_write1(ptr %el)

; CHECK-LABEL: define void @memchr_other(
; CHECK-NOT:   __tsan_evconf_latch
; CHECK:       call void @__tsan_write1(ptr %el)

; The guard of the call-free loop is read in the preheader (the entry block),
; before the loop header.
; ON-LABEL: define void @loop_hoist(
; ON:       entry:
; ON:       __tsan_evconf_latch
; ON:       loop:
; ON-NOT:   __tsan_evconf_latch
; ON:       call void @__tsan_read1(ptr %p)
; ON:       ret void

; ON-LABEL: define void @loop_call(
; ON:       loop:
; ON:       call void @sink()
; ON:       __tsan_evconf_latch
; ON:       call void @__tsan_read1(ptr %p)

; Removal-mode DE with the guard (A35 test 6): a covered read, a lend (it takes
; a mutex), then the same read. The lend is a release, so DE keeps the second
; check, and it is still guarded; the twin without the lend has the second read
; removed by DE.
; DE-LABEL: define void @de_lend(
; DE:       call void @__tsan_read1(ptr %rb)
; DE:       {{call|invoke}} void @logger_add_watcher()
; DE:       __tsan_evconf_latch
; DE:       call void @__tsan_read1(ptr %rb)
; DE-LABEL: define void @de_nolend(
; DE:       call void @__tsan_read1(ptr %rb)
; DE-NOT:   call void @__tsan_read1(ptr %rb)
; DE:       ret void

; A latch store inlined into a call-free loop (A35b): the loop sets the latch
; itself, so its guard is read at the access, not hoisted.
; ON-LABEL: define void @loop_latch(
; ON:       loop:
; ON:       store atomic i32 1, ptr @__tsan_evconf_latch seq_cst
; ON:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ON:       call void @__tsan_read1(ptr %p)

; The same loop with the latch store's metadata gone (A35c: merging can drop
; custom metadata): it is recognised by its target, keeps the guard in the loop,
; and is not instrumented.
; ON-LABEL: define void @loop_latch_nomd(
; ON:       loop:
; ON-NOT:   __tsan_atomic32_store
; ON:       store atomic i32 1, ptr @__tsan_evconf_latch seq_cst
; ON:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ON:       call void @__tsan_read1(ptr %p)

; ON-LABEL: define void @logger_add_watcher(
; ON:       store atomic i32 1, ptr @__tsan_evconf_latch seq_cst
; OFF-LABEL: define void @logger_add_watcher(
; OFF-NOT:  __tsan_evconf_latch
; OFF:      ret void

;--- spec.txt
# memcached-shaped spec
struct conn
field 168
field 176
ptr-into-arg0 memchr
guard-zero settings 228 4
guard-null ext_storage
latch logger_add_watcher

;--- bad.txt
struct conn
field 168

;--- main.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global [16 x i8] zeroinitializer
@settings = global [256 x i8] zeroinitializer
@ext_storage = global ptr null
@fp = global ptr null
@__tsan_evconf_latch = weak global i32 0, align 4

declare ptr @memchr(ptr, i32, i64) nounwind
declare void @sink() nounwind

define void @direct(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %b = load i8, ptr %rb, align 1, !tbaa !7
  ret void
}

define void @other_field(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !6
  %b = load i8, ptr %rb, align 1, !tbaa !7
  ret void
}

define void @rcurr(ptr %c, i64 %i) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %c, i64 176
  %r = load ptr, ptr %f, align 8, !tbaa !5
  %q = getelementptr inbounds i8, ptr %r, i64 %i
  store i8 0, ptr %q, align 1, !tbaa !7
  ret void
}

define void @mixed_phi(ptr %c, i1 %k) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  br i1 %k, label %a, label %b
a:
  br label %j
b:
  br label %j
j:
  %p = phi ptr [ %rb, %a ], [ @g, %b ]
  %v = load i8, ptr %p, align 1, !tbaa !7
  ret void
}

define internal void @parse(ptr %cmd) sanitize_thread {
  %v = load i8, ptr %cmd, align 1, !tbaa !7
  ret void
}

define internal void @parse_mixed(ptr %cmd) sanitize_thread {
  %v = load i8, ptr %cmd, align 1, !tbaa !7
  ret void
}

define internal void @parse_taken(ptr %cmd) sanitize_thread {
  %v = load i8, ptr %cmd, align 1, !tbaa !7
  ret void
}

define void @via_param(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  call void @parse(ptr %rb)
  call void @parse_mixed(ptr %rb)
  call void @parse_taken(ptr %rb)
  ret void
}

define void @param_mixed() sanitize_thread {
  call void @parse_mixed(ptr @g)
  store ptr @parse_taken, ptr @fp, align 8
  ret void
}

define void @memchr_el(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %el = call ptr @memchr(ptr %rb, i32 10, i64 64)
  store i8 0, ptr %el, align 1, !tbaa !7
  ret void
}

define void @memchr_other(ptr %c) sanitize_thread {
  %el = call ptr @memchr(ptr @g, i32 10, i64 16)
  store i8 0, ptr %el, align 1, !tbaa !7
  ret void
}

define void @loop_hoist(ptr %c, i64 %n) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %p = getelementptr inbounds i8, ptr %rb, i64 %i
  %v = load i8, ptr %p, align 1, !tbaa !7
  %i1 = add nuw i64 %i, 1
  %d = icmp eq i64 %i1, %n
  br i1 %d, label %exit, label %loop
exit:
  ret void
}

define void @loop_call(ptr %c, i64 %n) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  call void @sink()
  %p = getelementptr inbounds i8, ptr %rb, i64 %i
  %v = load i8, ptr %p, align 1, !tbaa !7
  %i1 = add nuw i64 %i, 1
  %d = icmp eq i64 %i1, %n
  br i1 %d, label %exit, label %loop
exit:
  ret void
}

@mu = global [40 x i8] zeroinitializer
declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)

define void @loop_latch(ptr %c, i64 %n) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  store atomic i32 1, ptr @__tsan_evconf_latch seq_cst, align 4, !tsan.evconf.latch !8, !nosanitize !8
  %p = getelementptr inbounds i8, ptr %rb, i64 %i
  %v = load i8, ptr %p, align 1, !tbaa !7
  %i1 = add nuw i64 %i, 1
  %d = icmp eq i64 %i1, %n
  br i1 %d, label %exit, label %loop
exit:
  ret void
}

define void @loop_latch_nomd(ptr %c, i64 %n) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  store atomic i32 1, ptr @__tsan_evconf_latch seq_cst, align 4
  %p = getelementptr inbounds i8, ptr %rb, i64 %i
  %v = load i8, ptr %p, align 1, !tbaa !7
  %i1 = add nuw i64 %i, 1
  %d = icmp eq i64 %i1, %n
  br i1 %d, label %exit, label %loop
exit:
  ret void
}


define void @logger_add_watcher() sanitize_thread {
  call i32 @pthread_mutex_lock(ptr @mu)
  call i32 @pthread_mutex_unlock(ptr @mu)
  ret void
}

define void @de_lend(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %v1 = load i8, ptr %rb, align 1, !tbaa !7
  call void @logger_add_watcher()
  %v2 = load i8, ptr %rb, align 1, !tbaa !7
  ret void
}

define void @de_nolend(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %v1 = load i8, ptr %rb, align 1, !tbaa !7
  %v2 = load i8, ptr %rb, align 1, !tbaa !7
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168, !2, i64 176}
!4 = !{!3, !2, i64 168}
!5 = !{!3, !2, i64 176}
!6 = !{!3, !2, i64 0}
!7 = !{!1, !1, i64 0}
!8 = !{}
