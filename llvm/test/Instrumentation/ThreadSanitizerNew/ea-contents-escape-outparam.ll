; -tsan-ea-contents-escape, top-down: a callee that writes into its caller's
; slot, where the caller publishes what the slot holds (audit A33c T-c1). In
; every case the object the callee stores into the slot is published by the
; caller, so the callee's write to it stays checked. Twins differ in one thing
; (the caller only writes through what it loads, publishing nothing) and lose
; the check in every configuration.
;   multi / multi_rev     *m = t; *out = m, and the reverse order
;   pp                    **out = t (a store through a loaded pointer)
;   chain                 F(out) calls G(out), and G stores
;   mcpy                  memcpy from a local holding t into out
;   strtolp               strtol(buf, out, 10): buf is the stored pointer
;   rec                   a recursive writer (closed conservatively: its twin
;                         keeps the check too)
;   field / field_o0      out->f = t through a byte GEP, and a typed GEP on a
;                         spilled parameter (-O0 shape)
;   mixed                 one caller publishes by contents, another fully
;   via_local             the callee publishes out's own address through a
;                         local (M-c1): its write to *out stays checked

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape=false -S | FileCheck %s --check-prefix=CHECK
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -S | FileCheck %s --check-prefix=CHECK

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.S = type { ptr, ptr }
@g = global ptr null

declare void @publish(ptr)
declare noalias ptr @malloc(i64) nounwind
declare void @llvm.memcpy.p0.p0.i64(ptr noalias, ptr noalias, i64, i1)
declare i64 @strtol(ptr, ptr, i32) nounwind

; ---- multi ----
; CHECK-LABEL: define internal void @w_multi(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_multi(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  %m = call ptr @malloc(i64 8)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %m, align 8
  store ptr %m, ptr %out, align 8
  ret void
}
; CHECK-LABEL: define internal void @w_multi_rev(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_multi_rev(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  %m = call ptr @malloc(i64 8)
  store i32 42, ptr %t, align 4
  store ptr %m, ptr %out, align 8
  store ptr %t, ptr %m, align 8
  ret void
}
; CHECK-LABEL: define internal void @w_multi_tw(
; CHECK-NOT:   call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_multi_tw(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  %m = call ptr @malloc(i64 8)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %m, align 8
  store ptr %m, ptr %out, align 8
  ret void
}

; ---- pp: **out = t ----
; CHECK-LABEL: define internal void @w_pp(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_pp(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  %p = load ptr, ptr %out, align 8
  store ptr %t, ptr %p, align 8
  ret void
}

; ---- chain: F(out) -> G(out) ----
; CHECK-LABEL: define internal void @w_g(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_g(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %out, align 8
  ret void
}
define internal void @w_f(ptr %out) noinline sanitize_thread {
  call void @w_g(ptr %out)
  ret void
}
; CHECK-LABEL: define internal void @w_g_tw(
; CHECK-NOT:   call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_g_tw(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %out, align 8
  ret void
}
define internal void @w_f_tw(ptr %out) noinline sanitize_thread {
  call void @w_g_tw(ptr %out)
  ret void
}

; ---- mcpy ----
; CHECK-LABEL: define internal void @w_mcpy(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_mcpy(ptr %out) noinline sanitize_thread {
  %loc = alloca ptr, align 8
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %loc, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr %out, ptr %loc, i64 8, i1 false)
  ret void
}
; CHECK-LABEL: define internal void @w_mcpy_tw(
; CHECK-NOT:   call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_mcpy_tw(ptr %out) noinline sanitize_thread {
  %loc = alloca ptr, align 8
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %loc, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr %out, ptr %loc, i64 8, i1 false)
  ret void
}

; ---- strtolp: strtol stores (a pointer into) buf through out ----
; CHECK-LABEL: define internal void @w_strtol(
; CHECK:       call void @__tsan_write1(ptr %buf)
; CHECK:       ret void
define internal void @w_strtol(ptr %out) noinline sanitize_thread {
  %buf = call ptr @malloc(i64 8)
  store i8 49, ptr %buf, align 1
  %r = call i64 @strtol(ptr %buf, ptr %out, i32 10)
  ret void
}
; CHECK-LABEL: define internal void @w_strtol_tw(
; CHECK-NOT:   call void @__tsan_write1(ptr %buf)
; CHECK:       ret void
define internal void @w_strtol_tw(ptr %out) noinline sanitize_thread {
  %buf = call ptr @malloc(i64 8)
  store i8 49, ptr %buf, align 1
  %r = call i64 @strtol(ptr %buf, ptr %out, i32 10)
  ret void
}

; ---- rec ----
; CHECK-LABEL: define internal void @w_rec(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_rec(ptr %out, i32 %n) noinline sanitize_thread {
entry:
  %c = icmp sgt i32 %n, 0
  br i1 %c, label %again, label %done
again:
  %n1 = sub i32 %n, 1
  call void @w_rec(ptr %out, i32 %n1)
  br label %done
done:
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %out, align 8
  ret void
}

; ---- field: out->f = t ----
; CHECK-LABEL: define internal void @w_field(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_field(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  %f = getelementptr inbounds i8, ptr %out, i64 8
  store ptr %t, ptr %f, align 8
  ret void
}
; CHECK-LABEL: define internal void @w_field_tw(
; CHECK-NOT:   call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_field_tw(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  %f = getelementptr inbounds i8, ptr %out, i64 8
  store ptr %t, ptr %f, align 8
  ret void
}
; CHECK-LABEL: define internal void @w_field_o0(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_field_o0(ptr %out) noinline sanitize_thread {
  %out.addr = alloca ptr, align 8
  store ptr %out, ptr %out.addr, align 8
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  %p = load ptr, ptr %out.addr, align 8
  %f = getelementptr inbounds %struct.S, ptr %p, i32 0, i32 1
  store ptr %t, ptr %f, align 8
  ret void
}

; ---- mixed callers ----
; CHECK-LABEL: define internal void @w_mixed(
; CHECK:       call void @__tsan_write4(ptr %t)
; CHECK:       ret void
define internal void @w_mixed(ptr %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %out, align 8
  ret void
}

; ---- via_local (M-c1): the callee publishes out's own address ----
; CHECK-LABEL: define internal void @w_via_local(
; CHECK:       call void @__tsan_write8(ptr %out)
; CHECK:       ret void
define internal void @w_via_local(ptr %out) noinline sanitize_thread {
  %ls = alloca ptr, align 8
  store ptr %out, ptr %ls, align 8
  %p = load ptr, ptr %ls, align 8
  call void @publish(ptr %p)
  store ptr null, ptr %out, align 8
  ret void
}

; ---- callers ----
define void @c_pub_multi() sanitize_thread {
  %s1 = alloca ptr, align 8
  %s2 = alloca ptr, align 8
  call void @w_multi(ptr %s1)
  %v1 = load ptr, ptr %s1, align 8
  call void @publish(ptr %v1)
  call void @w_multi_rev(ptr %s2)
  %v2 = load ptr, ptr %s2, align 8
  call void @publish(ptr %v2)
  ret void
}
define void @c_tw_multi() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_multi_tw(ptr %s)
  %v = load ptr, ptr %s, align 8
  store i64 0, ptr %v, align 8
  ret void
}
define void @c_pp() sanitize_thread {
  %slot2 = alloca ptr, align 8
  %s = alloca ptr, align 8
  store ptr %slot2, ptr %s, align 8
  call void @w_pp(ptr %s)
  %v = load ptr, ptr %slot2, align 8
  call void @publish(ptr %v)
  ret void
}
define void @c_chain() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_f(ptr %s)
  %v = load ptr, ptr %s, align 8
  call void @publish(ptr %v)
  ret void
}
define void @c_chain_tw() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_f_tw(ptr %s)
  %v = load ptr, ptr %s, align 8
  store i32 7, ptr %v, align 4
  ret void
}
define void @c_mcpy() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_mcpy(ptr %s)
  %v = load ptr, ptr %s, align 8
  call void @publish(ptr %v)
  ret void
}
define void @c_mcpy_tw() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_mcpy_tw(ptr %s)
  %v = load ptr, ptr %s, align 8
  store i32 7, ptr %v, align 4
  ret void
}
define void @c_strtol() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_strtol(ptr %s)
  %v = load ptr, ptr %s, align 8
  call void @publish(ptr %v)
  ret void
}
define void @c_strtol_tw() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_strtol_tw(ptr %s)
  %v = load ptr, ptr %s, align 8
  store i8 0, ptr %v, align 1
  ret void
}
define void @c_rec() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_rec(ptr %s, i32 3)
  %v = load ptr, ptr %s, align 8
  call void @publish(ptr %v)
  ret void
}
define void @c_field() sanitize_thread {
  %s = alloca [2 x ptr], align 8
  call void @w_field(ptr %s)
  %f = getelementptr inbounds i8, ptr %s, i64 8
  %v = load ptr, ptr %f, align 8
  call void @publish(ptr %v)
  %s2 = alloca %struct.S, align 8
  call void @w_field_o0(ptr %s2)
  %f2 = getelementptr inbounds %struct.S, ptr %s2, i32 0, i32 1
  %v2 = load ptr, ptr %f2, align 8
  call void @publish(ptr %v2)
  ret void
}
define void @c_field_tw() sanitize_thread {
  %s = alloca [2 x ptr], align 8
  call void @w_field_tw(ptr %s)
  %f = getelementptr inbounds i8, ptr %s, i64 8
  %v = load ptr, ptr %f, align 8
  store i32 7, ptr %v, align 4
  ret void
}
define void @c_mixed_contents() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_mixed(ptr %s)
  %v = load ptr, ptr %s, align 8
  call void @publish(ptr %v)
  ret void
}
define void @c_mixed_full() sanitize_thread {
  %s = alloca ptr, align 8
  store ptr %s, ptr @g, align 8
  call void @w_mixed(ptr %s)
  ret void
}
define void @c_via_local() sanitize_thread {
  %s = alloca ptr, align 8
  call void @w_via_local(ptr %s)
  %v = load ptr, ptr %s, align 8
  call void @publish(ptr %v)
  ret void
}
