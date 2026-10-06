; -tsan-evconf-args: a covered-arg function gets a clone in which that argument
; is covered, and a call passing a covered pointer there calls the clone:
;   covered_indirect / uncovered_indirect  through a function pointer, tested
;                          at run time against the function; a global
;                          argument keeps the plain call
;   covered_direct / mixed_direct / mixed_phi  a direct call calls the clone;
;                          a select, or a phi, of rbuf and a global keeps the
;                          original
;   covered_call           a clone with a call in it reads the guard at each
;                          access, as any function does
;   covered_weak / covered_int  an interposable definition, and an internal
;                          one, are not cloned
;   covered_wrongtype      a call whose function type is no named function's
;                          is not dispatched (an indirect call of a matching
;                          type is dispatched to the first directive's clone)
;   covered_latch / covered_mem  a clone with an inlined latch store, and one
;                          with a memory intrinsic, read the guard at each
;                          access (audit A50 M1)
;   covered_first          an access ahead of the clone's entry point reads its
;                          own guard
;   use_indirect / use_direct  in a unit without the definition, the call
;                          also tests that the clone was linked in
; A call to a function that may unwind becomes an invoke under TSan's cleanup,
; so the checks of such calls accept either.
; The clone with no call reads its guard once, in its entry block. Its name
; carries the spec's digest: a unit built under another spec references
; another name (A50 L3). The extern_weak reference is not dso_local, and its
; null test survives -O2 (L2). Without the flag, the spec's covered-arg lines
; change nothing, and the thread-count guard gives a module the verifier
; accepts.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -S | FileCheck %s --check-prefix=ARGS
; RUN: opt < %t/other.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -S | FileCheck %s --check-prefix=UNIT
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -S | FileCheck %s --check-prefix=OFF
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -S -o %t/off.ll
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/nocov.txt -tsan-evconf-args -S -o %t/nocov.ll
; RUN: cmp %t/off.ll %t/nocov.ll
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-use-active-thread-count -disable-output
; The unsound control is refused unless it is allowed explicitly (audit A54 L7).
; RUN: not opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-evconf-args-unsound-entry -disable-output 2>&1 | FileCheck %s --check-prefix=UNSOUND
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-evconf-args-unsound-entry -tsan-allow-unsound-controls -disable-output
; A function-only run refuses it as well (A54b I1).
; RUN: not opt < %t/main.ll -passes='function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args-unsound-entry -disable-output 2>&1 | FileCheck %s --check-prefix=UNSOUND

; UNSOUND: -tsan-evconf-args-unsound-entry is an unsound negative-test control; it needs -tsan-allow-unsound-controls
; RUN: opt < %t/other.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -S | opt -O2 -S | FileCheck %s --check-prefix=O2
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -S -o %t/a.ll
; RUN: opt < %t/other.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/specb.txt -tsan-evconf-args -S -o %t/b.ll
; RUN: cat %t/a.ll %t/b.ll | FileCheck %s --check-prefix=DIGEST

; DIGEST:     define i32 @hashfn.evconf0.[[D:[0-9A-F]+]](
; DIGEST-NOT: @hashfn.evconf0.[[D]]
; DIGEST:     declare extern_weak i32 @hashfn.evconf0.{{[0-9A-F]+}}(ptr, i64)

; O2:         icmp {{eq|ne}} {{\(?}}ptr @hashfn.evconf0.{{[0-9A-F]+}}, {{(ptr )?}}null
; O2:         declare extern_weak i32 @hashfn.evconf0.{{[0-9A-F]+}}(ptr, i64)

; OFF-NOT: evconf0
; OFF-NOT: tsan.evconf.is

; The original keeps its checks unguarded.
; ARGS-LABEL: define i32 @hashfn(
; ARGS-NOT:   __tsan_evconf_latch
; ARGS:       call void @__tsan_read4(ptr %p)
; ARGS-NOT:   __tsan_evconf_latch
; ARGS:       ret i32

; ARGS-LABEL: define i32 @covered_indirect(
; ARGS:       %fp = load ptr, ptr @hash
; ARGS-NOT:   load ptr, ptr @hash
; ARGS:       %tsan.evconf.is = icmp eq ptr %fp, @hashfn
; ARGS-NOT:   tsan.evconf.linked
; ARGS:       br i1 %tsan.evconf.is
; ARGS:       {{call|invoke}} i32 @hashfn.evconf0.{{[0-9A-F]+}}(ptr %rb, i64 8)
; ARGS:       {{call|invoke}} i32 %fp(ptr %rb, i64 8)
; ARGS:       %tsan.evconf.ret = phi i32
; ARGS:       ret i32 %tsan.evconf.ret

; ARGS-LABEL: define i32 @uncovered_indirect(
; ARGS-NOT:   tsan.evconf
; ARGS:       {{call|invoke}} i32 %fp(ptr @g, i64 8)

; ARGS-LABEL: define i32 @covered_direct(
; ARGS-NOT:   tsan.evconf.is
; ARGS:       {{call|invoke}} i32 @hashfn.evconf0.{{[0-9A-F]+}}(ptr %rb, i64 8)
; ARGS-NOT:   {{call|invoke}} i32 @hashfn(

; ARGS-LABEL: define i32 @mixed_direct(
; ARGS-NOT:   evconf0
; ARGS:       {{call|invoke}} i32 @hashfn(ptr %p, i64 8)

; ARGS-LABEL: define i32 @mixed_phi(
; ARGS-NOT:   evconf0
; ARGS:       {{call|invoke}} i32 @hashfn(ptr %p, i64 8)

; ARGS-LABEL: define i32 @covered_call(
; ARGS:       {{call|invoke}} i32 @hashcall.evconf0.{{[0-9A-F]+}}(ptr %rb)

; ARGS-LABEL: define i32 @covered_weak(
; ARGS:       {{call|invoke}} i32 @hashweak(ptr %rb)

; ARGS-LABEL: define i32 @covered_int(
; ARGS:       {{call|invoke}} i32 @hashint(ptr %rb)

; ARGS-LABEL: define i32 @covered_wrongtype(
; ARGS-NOT:   tsan.evconf.is
; ARGS:       {{call|invoke}} i32 %fp(ptr %rb, i32 1)

; ARGS-LABEL: define i32 @covered_latch(
; ARGS:       {{call|invoke}} i32 @hashlatch.evconf0.{{[0-9A-F]+}}(ptr %rb)

; ARGS-LABEL: define i32 @covered_mem(
; ARGS:       {{call|invoke}} i32 @hashmem.evconf0.{{[0-9A-F]+}}(ptr %rb)

; ARGS-LABEL: define i32 @covered_first(
; ARGS:       {{call|invoke}} i32 @hashfirst.evconf0.{{[0-9A-F]+}}(ptr %rb)

; The clones, after everything else. The call-free one reads its guard once,
; in the entry block ahead of its first instruction that touches no memory;
; the loop and the tail read none.
; ARGS-LABEL: define i32 @hashfn.evconf0.{{[0-9A-F]+}}(
; ARGS:       entry:
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       lshr i64 %n, 2
; ARGS-NOT:   __tsan_evconf_latch
; ARGS:       call void @__tsan_read4(ptr %p)
; ARGS-NOT:   __tsan_evconf_latch
; ARGS:       call void @__tsan_read1(ptr %t1)
; ARGS:       ret i32

; With a call in it, each access reads the guard.
; ARGS-LABEL: define i32 @hashcall.evconf0.{{[0-9A-F]+}}(
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       call void @__tsan_read1(ptr %key)
; ARGS:       call void @sink()
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       call void @__tsan_read1(ptr %key)

; ARGS-NOT:   @hashweak.evconf0

; The first load is ahead of the entry point (the zext) and reads its own
; guard; the second uses the one read at the entry point.
; ARGS-LABEL: define i32 @hashfirst.evconf0.{{[0-9A-F]+}}(
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       call void @__tsan_read1(ptr %key)
; ARGS:       load i8, ptr %key
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       zext i8
; ARGS-NOT:   __tsan_evconf_latch
; ARGS:       call void @__tsan_read1(ptr %q)

; A latch store inlined into the body (A35b) sets the latch between the two
; reads: each reads the guard.
; ARGS-LABEL: define i32 @hashlatch.evconf0.{{[0-9A-F]+}}(
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       call void @__tsan_read1(ptr %key)
; ARGS:       store atomic i32 1, ptr @__tsan_evconf_latch seq_cst
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       call void @__tsan_read1(ptr %key)

; A memory intrinsic counts as a call (A46 M1).
; ARGS-LABEL: define i32 @hashmem.evconf0.{{[0-9A-F]+}}(
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       call void @__tsan_read1(ptr %key)
; ARGS:       memset
; ARGS:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ARGS:       call void @__tsan_read1(ptr %key)
; ARGS-NOT:   @hashint.evconf0

; UNIT-LABEL: define i32 @use_indirect(
; UNIT:       %tsan.evconf.is = icmp eq ptr %fp, @hashfn
; UNIT:       %tsan.evconf.linked = icmp ne ptr @hashfn.evconf0.{{[0-9A-F]+}}, null
; UNIT:       and i1 %tsan.evconf.is, %tsan.evconf.linked
; UNIT:       {{call|invoke}} i32 @hashfn.evconf0.{{[0-9A-F]+}}(ptr %rb, i64 8)
; UNIT:       {{call|invoke}} i32 %fp(ptr %rb, i64 8)
; UNIT-LABEL: define i32 @use_direct(
; UNIT-NOT:   tsan.evconf.is
; UNIT:       %tsan.evconf.linked = icmp ne ptr @hashfn.evconf0.{{[0-9A-F]+}}, null
; UNIT:       {{call|invoke}} i32 @hashfn.evconf0.{{[0-9A-F]+}}(ptr %rb, i64 8)
; UNIT:       {{call|invoke}} i32 @hashfn(ptr %rb, i64 8)
; UNIT:       declare extern_weak i32 @hashfn.evconf0.{{[0-9A-F]+}}(ptr, i64)

;--- spec.txt
struct conn
field 168
guard-zero settings 228 4
guard-null ext_storage
latch logger_add_watcher
covered-arg hashfn 0
covered-arg hashcall 0
covered-arg hashweak 0
covered-arg hashfirst 0
covered-arg hashlatch 0
covered-arg hashmem 0
covered-arg hashint 0

;--- specb.txt
# the same spec with a comment: another digest
struct conn
field 168
guard-zero settings 228 4
guard-null ext_storage
latch logger_add_watcher
covered-arg hashfn 0

;--- nocov.txt
struct conn
field 168
guard-zero settings 228 4
guard-null ext_storage
latch logger_add_watcher

;--- main.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global [16 x i8] zeroinitializer
@settings = global [256 x i8] zeroinitializer
@ext_storage = global ptr null
@hash = global ptr null
@__tsan_evconf_latch = weak global i32 0, align 4

declare void @sink() nounwind
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)

define i32 @hashfn(ptr %key, i64 %n) sanitize_thread {
entry:
  %nb = lshr i64 %n, 2
  %z = icmp eq i64 %nb, 0
  br i1 %z, label %tail, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %h = phi i32 [ 0, %entry ], [ %h1, %loop ]
  %p = getelementptr inbounds i32, ptr %key, i64 %i
  %v = load i32, ptr %p, align 4, !tbaa !9
  %h1 = xor i32 %h, %v
  %i1 = add i64 %i, 1
  %d = icmp eq i64 %i1, %nb
  br i1 %d, label %tail, label %loop
tail:
  %hh = phi i32 [ 0, %entry ], [ %h1, %loop ]
  %t1 = getelementptr inbounds i8, ptr %key, i64 %n
  %b = load i8, ptr %t1, align 1, !tbaa !7
  %bz = zext i8 %b to i32
  %r = xor i32 %hh, %bz
  ret i32 %r
}

define i32 @hashcall(ptr %key) sanitize_thread {
  %v = load i8, ptr %key, align 1, !tbaa !7
  call void @sink()
  %w = load i8, ptr %key, align 1, !tbaa !7
  %s = add i8 %v, %w
  %r = zext i8 %s to i32
  ret i32 %r
}

define weak i32 @hashweak(ptr %key) sanitize_thread {
  %v = load i8, ptr %key, align 1, !tbaa !7
  %r = zext i8 %v to i32
  ret i32 %r
}

define i32 @hashfirst(ptr %key) sanitize_thread {
entry:
  %b0 = load i8, ptr %key, align 1, !tbaa !7
  %x = zext i8 %b0 to i32
  %q = getelementptr inbounds i8, ptr %key, i64 1
  %b1 = load i8, ptr %q, align 1, !tbaa !7
  %y = zext i8 %b1 to i32
  %r = add i32 %x, %y
  ret i32 %r
}

define i32 @hashlatch(ptr %key) sanitize_thread {
  %v = load i8, ptr %key, align 1, !tbaa !7
  store atomic i32 1, ptr @__tsan_evconf_latch seq_cst, align 4
  %w = load i8, ptr %key, align 1, !tbaa !7
  %s = add i8 %v, %w
  %r = zext i8 %s to i32
  ret i32 %r
}

define i32 @hashmem(ptr %key) sanitize_thread {
  %buf = alloca [8 x i8], align 1
  %v = load i8, ptr %key, align 1, !tbaa !7
  call void @llvm.memset.p0.i64(ptr %buf, i8 0, i64 8, i1 false)
  %w = load i8, ptr %key, align 1, !tbaa !7
  %s = add i8 %v, %w
  %r = zext i8 %s to i32
  ret i32 %r
}

define internal i32 @hashint(ptr %key) sanitize_thread {
  %v = load i8, ptr %key, align 1, !tbaa !7
  %r = zext i8 %v to i32
  ret i32 %r
}

define i32 @covered_indirect(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %fp = load ptr, ptr @hash, align 8, !tbaa !11
  %h = call i32 %fp(ptr %rb, i64 8)
  ret i32 %h
}

define i32 @uncovered_indirect() sanitize_thread {
  %fp = load ptr, ptr @hash, align 8, !tbaa !11
  %h = call i32 %fp(ptr @g, i64 8)
  ret i32 %h
}

define i32 @covered_direct(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %h = call i32 @hashfn(ptr %rb, i64 8)
  ret i32 %h
}

define i32 @mixed_direct(ptr %c, i1 %k) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %p = select i1 %k, ptr %rb, ptr @g
  %h = call i32 @hashfn(ptr %p, i64 8)
  ret i32 %h
}

define i32 @mixed_phi(ptr %c, i1 %k) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  br i1 %k, label %a, label %b
a:
  br label %j
b:
  br label %j
j:
  %p = phi ptr [ %rb, %a ], [ @g, %b ]
  %h = call i32 @hashfn(ptr %p, i64 8)
  ret i32 %h
}

define i32 @covered_call(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %h = call i32 @hashcall(ptr %rb)
  ret i32 %h
}

define i32 @covered_weak(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %h = call i32 @hashweak(ptr %rb)
  ret i32 %h
}

define i32 @covered_int(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %h = call i32 @hashint(ptr %rb)
  ret i32 %h
}

define i32 @covered_wrongtype(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %fp = load ptr, ptr @hash, align 8, !tbaa !11
  %h = call i32 %fp(ptr %rb, i32 1)
  ret i32 %h
}

define i32 @covered_latch(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %h = call i32 @hashlatch(ptr %rb)
  ret i32 %h
}

define i32 @covered_mem(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %h = call i32 @hashmem(ptr %rb)
  ret i32 %h
}

define i32 @covered_first(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %h = call i32 @hashfirst(ptr %rb)
  ret i32 %h
}

define void @logger_add_watcher() sanitize_thread {
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168}
!4 = !{!3, !2, i64 168}
!7 = !{!1, !1, i64 0}
!9 = !{!10, !10, i64 0}
!10 = !{!"int", !1, i64 0}
!11 = !{!2, !2, i64 0}

;--- other.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@settings = external global [256 x i8]
@ext_storage = external global ptr
@hash = external global ptr

declare i32 @hashfn(ptr, i64)

define i32 @use_indirect(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %fp = load ptr, ptr @hash, align 8, !tbaa !11
  %h = call i32 %fp(ptr %rb, i64 8)
  ret i32 %h
}

define i32 @use_direct(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %h = call i32 @hashfn(ptr %rb, i64 8)
  ret i32 %h
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168}
!4 = !{!3, !2, i64 168}
!11 = !{!2, !2, i64 0}
