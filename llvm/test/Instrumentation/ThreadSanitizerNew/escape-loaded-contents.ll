; What memory holds is not modelled: a pointer loaded from memory counts as
; escaped, a value loaded from memory and stored elsewhere publishes the memory
; it came from, and a few ways around those rules are closed. Found by the
; second audit of the escape-analysis fixes (shapes 35, 45-47).
;
; Negatives (the write stays):
; @sibling: `a->q = &l; *a->p = 1` -- one pointee the function saw, in any
;   field, vouched for a pointer the caller had put in another (paths collapse
;   to byte offsets at -O1 and above); *a->p is the caller's @g.
; @pub_writer: @pub stores a pointer it loaded from its argument into @gp; the
;   caller's l, whose address the argument's slot held, is published.
; @copy_i64: an 8-byte copy of a pointer lowered to load/store i64.
; @copy_vec: a <2 x ptr> loaded from a local pair holding &l, stored to a global.
; @copy_phi: an i64 that is a phi of two loads of a slot holding &l.
; @self_pair: `*a->p = a->q` in a callee whose argument is only read: both sides
;   come out of one object, and the caller's l (in a->q) goes to @gp (a->p).
; @intphi: an inttoptr of a phi of two i64 call results (addresses of @g, @h).
; @own_strchr: a program's own strchr returning @gbuf is not the library's, so
;   its result is not a pointer into the local argument.
; @memcpy_chk: the fortified copy publishes its source's contents.
; @nested: &s.inner is published; s.inner.f through two GEPs is part of it.
; Pointer bytes moved as integer data some other way: @via_return (a callee
; returns the loaded i64), @via_arith (xor on the loaded bytes), @via_narrow
; (the low 32 bits). The write stays; with -tsan-ea-integer-copies-escape=false
; (measurement only) l is left local.
; Positive twin: @direct writes a local through a GEP; its address is stored
; into another local only (so TSan's own capture check does not decide), never
; loaded or published; the write is elided.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s --check-prefixes=CHECK,CLOSURE
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-integer-copies-escape=false -S | FileCheck %s --check-prefixes=CHECK,NOCLOSURE

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.nest = type { i32, { i32, i32, i32 } }

@g = global i32 0, align 4
@h = global i32 0, align 4
@gp = global ptr null, align 8
@gslot = global i64 0, align 8
@gslot32 = global i32 0, align 4
@gpair = global <2 x ptr> zeroinitializer, align 16
@gbuf = global [16 x i8] zeroinitializer, align 1

declare ptr @__memcpy_chk(ptr, ptr, i64, i64)

define internal void @sibling_callee(ptr %a) sanitize_thread {
  %l = alloca i32, align 4
  %q = getelementptr inbounds i8, ptr %a, i64 8
  store ptr %l, ptr %q, align 8
  %p = load ptr, ptr %a, align 8
  store i32 1, ptr %p, align 4
  store ptr null, ptr %q, align 8
  ret void
}

; CHECK-LABEL: define internal void @sibling_callee(
; CHECK: call void @__tsan_write4(ptr %p)
define void @sibling() sanitize_thread {
  %st = alloca [2 x ptr], align 8
  store ptr @g, ptr %st, align 8
  call void @sibling_callee(ptr %st)
  ret void
}

define internal void @pub(ptr %in) {
  %v = load ptr, ptr %in, align 8
  store ptr %v, ptr @gp, align 8
  ret void
}

; CHECK-LABEL: define void @pub_writer(
; CHECK: call void @__tsan_write4(ptr %l)
define void @pub_writer() sanitize_thread {
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  call void @pub(ptr %p)
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @copy_i64(
; CHECK: call void @__tsan_write4(ptr %l)
define void @copy_i64() sanitize_thread {
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  %v = load i64, ptr %p, align 8
  store i64 %v, ptr @gslot, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @copy_vec(
; CHECK: call void @__tsan_write4(ptr %l)
define void @copy_vec() sanitize_thread {
  %l = alloca i32, align 4
  %pair = alloca <2 x ptr>, align 16
  store ptr %l, ptr %pair, align 16
  %v = load <2 x ptr>, ptr %pair, align 16
  store <2 x ptr> %v, ptr @gpair, align 16
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @copy_phi(
; CHECK: call void @__tsan_write4(ptr %l)
define void @copy_phi(i1 %c) sanitize_thread {
entry:
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  br i1 %c, label %a, label %b
a:
  %va = load i64, ptr %p, align 8
  br label %j
b:
  %vb = load i64, ptr %p, align 8
  br label %j
j:
  %v = phi i64 [ %va, %a ], [ %vb, %b ]
  store i64 %v, ptr @gslot, align 8
  store i32 1, ptr %l, align 4
  ret void
}

define internal void @self_pair_callee(ptr readonly %a) {
  %p = load ptr, ptr %a, align 8
  %qa = getelementptr inbounds i8, ptr %a, i64 8
  %q = load ptr, ptr %qa, align 8
  store ptr %q, ptr %p, align 8
  ret void
}

; CHECK-LABEL: define void @self_pair(
; CHECK: call void @__tsan_write4(ptr %l)
define void @self_pair() sanitize_thread {
  %l = alloca i32, align 4
  %st = alloca [2 x ptr], align 8
  store ptr @gp, ptr %st, align 8
  %sq = getelementptr inbounds i8, ptr %st, i64 8
  store ptr %l, ptr %sq, align 8
  call void @self_pair_callee(ptr %st)
  store i32 1, ptr %l, align 4
  ret void
}

define internal i64 @addr_g() {
  ret i64 ptrtoint (ptr @g to i64)
}
define internal i64 @addr_h() {
  ret i64 ptrtoint (ptr @h to i64)
}

; CHECK-LABEL: define void @intphi(
; CHECK: call void @__tsan_write4(ptr %p)
define void @intphi(i1 %c) sanitize_thread {
entry:
  br i1 %c, label %a, label %b
a:
  %ta = call i64 @addr_h()
  br label %j
b:
  %tb = call i64 @addr_g()
  br label %j
j:
  %t = phi i64 [ %ta, %a ], [ %tb, %b ]
  %p = inttoptr i64 %t to ptr
  store i32 1, ptr %p, align 4
  ret void
}

define internal ptr @strchr(ptr %s, i32 %c) {
  ret ptr @gbuf
}

; CHECK-LABEL: define void @own_strchr(
; CHECK: call void @__tsan_write1(ptr {{%p[0-9]*}})
define void @own_strchr() sanitize_thread {
  %loc = alloca [16 x i8], align 1
  store i8 97, ptr %loc, align 1
  %p = call ptr @strchr(ptr %loc, i32 122)
  store i8 1, ptr %p, align 1
  ret void
}

; CHECK-LABEL: define void @memcpy_chk(
; CHECK: call void @__tsan_write4(ptr %l)
define void @memcpy_chk() sanitize_thread {
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  %r = call ptr @__memcpy_chk(ptr @gp, ptr %p, i64 8, i64 8)
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @nested(
; CHECK: call void @__tsan_write4(ptr %f)
define void @nested() sanitize_thread {
  %s = alloca %struct.nest, align 4
  %inner = getelementptr inbounds %struct.nest, ptr %s, i64 0, i32 1
  store ptr %inner, ptr @gp, align 8
  %f = getelementptr inbounds { i32, i32, i32 }, ptr %inner, i64 0, i32 2
  store i32 1, ptr %f, align 4
  ret void
}

define internal i64 @peek(ptr readonly %pp) {
  %v = load i64, ptr %pp, align 8
  ret i64 %v
}

; CHECK-LABEL: define void @via_return(
; NOCLOSURE-NOT: call void @__tsan_write4(ptr %l)
; CLOSURE: call void @__tsan_write4(ptr %l)
; CHECK: ret void
define void @via_return() sanitize_thread {
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  %v = call i64 @peek(ptr %p)
  store i64 %v, ptr @gslot, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @via_arith(
; NOCLOSURE-NOT: call void @__tsan_write4(ptr %l)
; CLOSURE: call void @__tsan_write4(ptr %l)
; CHECK: ret void
define void @via_arith() sanitize_thread {
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  %v = load i64, ptr %p, align 8
  %x = xor i64 %v, 12345
  store i64 %x, ptr @gslot, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @via_narrow(
; NOCLOSURE-NOT: call void @__tsan_write4(ptr %l)
; CLOSURE: call void @__tsan_write4(ptr %l)
; CHECK: ret void
define void @via_narrow() sanitize_thread {
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  %v = load i32, ptr %p, align 8
  store i32 %v, ptr @gslot32, align 4
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @direct(
; CHECK-NOT: call void @__tsan_write4
; CHECK: ret void
define void @direct() sanitize_thread {
  %s = alloca %struct.nest, align 4
  %slot = alloca ptr, align 8
  store ptr %s, ptr %slot, align 8
  %inner = getelementptr inbounds %struct.nest, ptr %s, i64 0, i32 1
  %f = getelementptr inbounds { i32, i32, i32 }, ptr %inner, i64 0, i32 2
  store i32 1, ptr %f, align 4
  ret void
}
