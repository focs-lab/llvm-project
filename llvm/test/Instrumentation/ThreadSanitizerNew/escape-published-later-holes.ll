; Accesses before a publication that the later-escape walk did not see (audit
; A8, EA-P2 and EA-P4). Each case has a twin differing in one thing that is
; still elided.
;
; @self_store: a callee stores its argument's own address into it; the caller
; writes x.val, then publishes x.self in a later block. The self-store recorded
; nothing and the walk took the load of x.self for a read, so the write was
; elided. Now the self-store through the argument escapes x at the call.
; @self_store_null (twin): the callee stores null there; nothing publishes x.
;
; @container_before: &x is stored into a fresh heap block before the write, and
; the block's contents are published after it. The walk followed only local
; containers and dropped the earlier store. Now a store into any non-global
; container on the access's path keeps the access. @container_unpublished
; (twin): the block's contents are never published, so x never escapes.
; @container_other_path (twin that reaches the walk): x is stored into the block
; and published on a path the write is not on; x escapes, the walk runs, and
; the store, on neither side of the write, still does not keep it.
;
; @setjmp_second: l is published on setjmp's first-return path, then longjmp;
; the write after the second return cannot reach the publication in the CFG.
; @setjmp_callee: a callee stores its argument into a heap box before a
; longjmp and publishes the box's contents after the second return; the pair
; box -> p is on the first path only, so p escaped nowhere and the caller's
; write to l after the call was elided (the caller has no setjmp). Escape
; analysis now concludes nothing in a function that calls setjmp: all of its
; objects and arguments escape. @plain_call_second and @plain_callee (twins):
; the same with a call that returns once.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.node = type { ptr, i64 }
@gp = global ptr null, align 8
@jb = global [200 x i8] zeroinitializer, align 16

declare noalias ptr @malloc(i64)
declare i32 @_setjmp(ptr) returns_twice
declare i32 @returns_once(ptr)
declare void @longjmp(ptr, i32) noreturn

define internal void @init_self(ptr %n) noinline {
  store ptr %n, ptr %n, align 8
  ret void
}

define internal void @init_null(ptr %n) noinline {
  store ptr null, ptr %n, align 8
  ret void
}

; CHECK-LABEL: @self_store(
; CHECK:       call void @__tsan_write8(ptr %val)
; CHECK-NEXT:  store i64 1, ptr %val
define void @self_store(i1 %c) sanitize_thread {
entry:
  %x = alloca %struct.node, align 8
  call void @init_self(ptr %x)
  %val = getelementptr inbounds %struct.node, ptr %x, i64 0, i32 1
  store i64 1, ptr %val, align 8
  br i1 %c, label %later, label %pub
later:
  br label %pub
pub:
  %self = load ptr, ptr %x, align 8
  store atomic ptr %self, ptr @gp monotonic, align 8
  ret void
}

; CHECK-LABEL: @self_store_null(
; CHECK-NOT:   call void @__tsan_write8(ptr %val)
; CHECK:       store i64 1, ptr %val
define void @self_store_null(i1 %c) sanitize_thread {
entry:
  %x = alloca %struct.node, align 8
  call void @init_null(ptr %x)
  %val = getelementptr inbounds %struct.node, ptr %x, i64 0, i32 1
  store i64 1, ptr %val, align 8
  br i1 %c, label %later, label %pub
later:
  br label %pub
pub:
  %self = load ptr, ptr %x, align 8
  store atomic ptr %self, ptr @gp monotonic, align 8
  ret void
}

; CHECK-LABEL: @container_before(
; CHECK:       call void @__tsan_write8(ptr %x)
; CHECK-NEXT:  store i64 1, ptr %x
define void @container_before(i1 %c) sanitize_thread {
entry:
  %x = alloca i64, align 8
  %box = call ptr @malloc(i64 8)
  store ptr %x, ptr %box, align 8
  store i64 1, ptr %x, align 8
  br i1 %c, label %later, label %pub
later:
  br label %pub
pub:
  %p = load ptr, ptr %box, align 8
  store atomic ptr %p, ptr @gp monotonic, align 8
  ret void
}

; CHECK-LABEL: @container_unpublished(
; CHECK-NOT:   call void @__tsan_write8(ptr %x)
; CHECK:       store i64 1, ptr %x
define void @container_unpublished(i1 %c) sanitize_thread {
entry:
  %x = alloca i64, align 8
  %box = call ptr @malloc(i64 8)
  store ptr %x, ptr %box, align 8
  store i64 1, ptr %x, align 8
  br i1 %c, label %later, label %pub
later:
  br label %pub
pub:
  store atomic ptr null, ptr @gp monotonic, align 8
  ret void
}

; CHECK-LABEL: @container_other_path(
; CHECK:       write:
; CHECK-NOT:   call void @__tsan_write8(ptr %x)
; CHECK:       store i64 1, ptr %x
define void @container_other_path(i1 %c) sanitize_thread {
entry:
  %x = alloca i64, align 8
  %box = call ptr @malloc(i64 8)
  br i1 %c, label %stash, label %write
stash:
  store ptr %x, ptr %box, align 8
  %p = load ptr, ptr %box, align 8
  store atomic ptr %p, ptr @gp monotonic, align 8
  ret void
write:
  store i64 1, ptr %x, align 8
  ret void
}

; CHECK-LABEL: @setjmp_second(
; CHECK:       second:
; CHECK-NEXT:  call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 2, ptr %l
define void @setjmp_second() sanitize_thread {
entry:
  %l = alloca i32, align 4
  %r = call i32 @_setjmp(ptr @jb) #0
  %first = icmp eq i32 %r, 0
  br i1 %first, label %pub, label %second
pub:
  store atomic ptr %l, ptr @gp monotonic, align 8
  call void @longjmp(ptr @jb, i32 1)
  unreachable
second:
  store i32 2, ptr %l, align 4
  ret void
}

; CHECK-LABEL: @plain_call_second(
; CHECK:       second:
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       store i32 2, ptr %l
define void @plain_call_second() sanitize_thread {
entry:
  %l = alloca i32, align 4
  %r = call i32 @returns_once(ptr @jb)
  %first = icmp eq i32 %r, 0
  br i1 %first, label %pub, label %second
pub:
  store atomic ptr %l, ptr @gp monotonic, align 8
  call void @longjmp(ptr @jb, i32 1)
  unreachable
second:
  store i32 2, ptr %l, align 4
  ret void
}

define internal void @stash_setjmp(ptr %p) noinline {
entry:
  %box = call ptr @malloc(i64 16)
  %r = call i32 @_setjmp(ptr @jb) #0
  %first = icmp eq i32 %r, 0
  br i1 %first, label %stash, label %pub
stash:
  store ptr %p, ptr %box, align 8
  call void @longjmp(ptr @jb, i32 1)
  unreachable
pub:
  %q = load ptr, ptr %box, align 8
  store atomic ptr %q, ptr @gp monotonic, align 8
  ret void
}

define internal void @stash_once(ptr %p) noinline {
entry:
  %box = call ptr @malloc(i64 16)
  %r = call i32 @returns_once(ptr @jb)
  %first = icmp eq i32 %r, 0
  br i1 %first, label %stash, label %pub
stash:
  store ptr %p, ptr %box, align 8
  call void @longjmp(ptr @jb, i32 1)
  unreachable
pub:
  %q = load ptr, ptr %box, align 8
  store atomic ptr %q, ptr @gp monotonic, align 8
  ret void
}

; CHECK-LABEL: @setjmp_callee(
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 2, ptr %l
define void @setjmp_callee() sanitize_thread {
entry:
  %l = alloca i32, align 4
  call void @stash_setjmp(ptr %l)
  store i32 2, ptr %l, align 4
  ret void
}

; CHECK-LABEL: @plain_callee(
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       store i32 2, ptr %l
define void @plain_callee() sanitize_thread {
entry:
  %l = alloca i32, align 4
  call void @stash_once(ptr %l)
  store i32 2, ptr %l, align 4
  ret void
}

attributes #0 = { returns_twice }
