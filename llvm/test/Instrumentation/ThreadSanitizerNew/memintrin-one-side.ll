; -tsan-memintrin-one-side: a memcpy/memmove whose source no other thread can
; access checks only its destination (__tsan_memcpy_nosrc/__tsan_memmove_nosrc).
; The source qualifies when it is a constant global defined here with its final
; contents (not a declaration, not interposable, in no explicit section: audit
; A18), or an alloca whose address is never captured -- stock TSan's rule for omitting plain accesses to locals
; (-tsan-omit-by-pointer-capturing). Escape analysis is not consulted: with or
; without it the answer is the same, and the both-sides toggle
; (memintrinsic-later-escape.ll) still takes a copy between two private locals
; first. Each dropped check has twins that differ in one thing and keep the
; two-sided call: a mutable global against the constant one, and a constant
; that is only declared, weak, sectioned, externally initialized, linkonce_odr
; or available_externally, reached through an interposable alias, or merged with
; a mutable global by a select or phi (an ordinary alias to the constant still
; qualifies); a local whose
; address is stored to a global, stored into itself (the copy would then
; publish it), or passed to an opaque call before or after the copy, against
; one whose address is never captured. Without the flag nothing changes and the
; _nosrc entries are not even declared.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-toggle-without-summary -tsan-memintrin-one-side -S | FileCheck %s --check-prefixes=CHECK,ONE,EA
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefixes=CHECK,OFF --implicit-check-not=_nosrc
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-memintrin-one-side -S | FileCheck %s --check-prefixes=CHECK,ONE,NOEA
; With stock's omission of uncaptured locals turned off, the local rule is off
; too; constants still qualify.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-toggle-without-summary -tsan-memintrin-one-side -tsan-omit-by-pointer-capturing=false -S | FileCheck %s --check-prefixes=CHECK,EA,NOOMIT

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

@cst = private unnamed_addr constant [64 x i8] c"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", align 16
@mut = global [64 x i8] zeroinitializer, align 16
@dst = global [64 x i8] zeroinitializer, align 16
@slot = global ptr null, align 8
@decl = external constant [64 x i8]
@weakc = weak constant [64 x i8] c"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", align 16
@secc = constant [64 x i8] c"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", section "S", align 16
@odrc = linkonce_odr constant [64 x i8] c"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", align 16
@extc = externally_initialized constant [64 x i8] c"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", align 16
@availc = available_externally constant [64 x i8] c"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", align 16
@acst = alias [64 x i8], ptr @cst
@wacst = weak alias [64 x i8], ptr @cst
@aweak = alias [64 x i8], ptr @weakc

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)
declare void @ext(ptr)

; CHECK-LABEL: define void @from_constant
; ONE: @__tsan_memcpy_nosrc(ptr @dst, ptr @cst, i64 %n)
; NOOMIT: @__tsan_memcpy_nosrc(ptr @dst, ptr @cst, i64 %n)
; OFF: @__tsan_memcpy(ptr @dst, ptr @cst, i64 %n)
define void @from_constant(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @cst, i64 %n, i1 false)
  ret void
}

; Twin: the same copy from a mutable global keeps its source check.
; CHECK-LABEL: define void @from_mutable
; CHECK: @__tsan_memcpy(ptr @dst, ptr @mut, i64 %n)
define void @from_mutable(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @mut, i64 %n, i1 false)
  ret void
}

; Constants that do not qualify (audit A18, F1-F3). A declaration is constant by
; its type only: a const view of a linker set whose entries another thread
; writes, or a C++ extern const with a dynamic initializer elsewhere.
; CHECK-LABEL: define void @from_declaration
; CHECK: @__tsan_memcpy(ptr @dst, ptr @decl, i64 %n)
define void @from_declaration(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @decl, i64 %n, i1 false)
  ret void
}

; A weak constant may be replaced at link time by a definition that is written.
; CHECK-LABEL: define void @from_weak_constant
; CHECK: @__tsan_memcpy(ptr @dst, ptr @weakc, i64 %n)
define void @from_weak_constant(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @weakc, i64 %n, i1 false)
  ret void
}

; A sectioned constant may be a linker-set sentinel read past its end.
; CHECK-LABEL: define void @from_sectioned_constant
; CHECK: @__tsan_memcpy(ptr @dst, ptr @secc, i64 %n)
define void @from_sectioned_constant(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @secc, i64 %n, i1 false)
  ret void
}

; An ODR constant: LLVM takes its copies to be equivalent, but a program that
; breaks the ODR may keep a copy that is written at run time (A18b, K5).
; CHECK-LABEL: define void @from_odr_constant
; CHECK: @__tsan_memcpy(ptr @dst, ptr @odrc, i64 %n)
define void @from_odr_constant(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @odrc, i64 %n, i1 false)
  ret void
}

; Externally initialized, or only available here (the kept copy is elsewhere).
; CHECK-LABEL: define void @from_externally_initialized
; CHECK: @__tsan_memcpy(ptr @dst, ptr @extc, i64 %n)
define void @from_externally_initialized(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @extc, i64 %n, i1 false)
  ret void
}

; CHECK-LABEL: define void @from_available_externally
; CHECK: @__tsan_memcpy(ptr @dst, ptr @availc, i64 %n)
define void @from_available_externally(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @availc, i64 %n, i1 false)
  ret void
}

; An ordinary alias resolves to the constant it names, and qualifies.
; CHECK-LABEL: define void @from_alias(
; ONE: @__tsan_memcpy_nosrc(ptr @dst, ptr @acst, i64 %n)
; NOOMIT: @__tsan_memcpy_nosrc(ptr @dst, ptr @acst, i64 %n)
; OFF: @__tsan_memcpy(ptr @dst, ptr @acst, i64 %n)
define void @from_alias(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @acst, i64 %n, i1 false)
  ret void
}

; A weak alias may be replaced at link time; an alias to a weak constant
; resolves to the weak constant.
; CHECK-LABEL: define void @from_weak_alias
; CHECK: @__tsan_memcpy(ptr @dst, ptr @wacst, i64 %n)
define void @from_weak_alias(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @wacst, i64 %n, i1 false)
  ret void
}

; CHECK-LABEL: define void @from_alias_to_weak
; CHECK: @__tsan_memcpy(ptr @dst, ptr @aweak, i64 %n)
define void @from_alias_to_weak(i64 %n) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr @aweak, i64 %n, i1 false)
  ret void
}

; A select or phi of the constant and a mutable global is not one object.
; CHECK-LABEL: define void @from_select
; CHECK: @__tsan_memcpy(ptr @dst, ptr %p, i64 %n)
define void @from_select(i1 %c, i64 %n) sanitize_thread {
  %p = select i1 %c, ptr @cst, ptr @mut
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %p, i64 %n, i1 false)
  ret void
}

; CHECK-LABEL: define void @from_phi
; CHECK: @__tsan_memcpy(ptr @dst, ptr %p, i64 %n)
define void @from_phi(i1 %c, i64 %n) sanitize_thread {
entry:
  br i1 %c, label %a, label %b
a:
  br label %join
b:
  br label %join
join:
  %p = phi ptr [ @cst, %a ], [ @mut, %b ]
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %p, i64 %n, i1 false)
  ret void
}

; A local whose address is never captured, copied into shared memory.
; CHECK-LABEL: define void @from_private(
; ONE: @__tsan_memcpy_nosrc(ptr @dst, ptr %loc, i64 %n)
; NOOMIT: @__tsan_memcpy(ptr @dst, ptr %loc, i64 %n)
; OFF: @__tsan_memcpy(ptr @dst, ptr %loc, i64 %n)
define void @from_private(i64 %n) sanitize_thread {
  %loc = alloca [64 x i8], align 16
  store i64 1, ptr %loc, align 16
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %loc, i64 %n, i1 false)
  ret void
}

; Twin: the same uncaptured local in a coroutine not yet split, which may be
; resumed on another thread.
; CHECK-LABEL: define void @from_private_in_presplit_coroutine
; CHECK: @__tsan_memcpy(ptr @dst, ptr %loc, i64 %n)
define void @from_private_in_presplit_coroutine(i64 %n) presplitcoroutine sanitize_thread {
  %loc = alloca [64 x i8], align 16
  store i64 1, ptr %loc, align 16
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %loc, i64 %n, i1 false)
  ret void
}

; Twins: the same local, its address captured.
; CHECK-LABEL: define void @from_published_local
; CHECK: @__tsan_memcpy(ptr @dst, ptr %loc, i64 %n)
define void @from_published_local(i64 %n) sanitize_thread {
  %loc = alloca [64 x i8], align 16
  store ptr %loc, ptr @slot, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %loc, i64 %n, i1 false)
  ret void
}

; Its own address stored into it: the copy itself would publish it.
; CHECK-LABEL: define void @from_self_referential_local
; CHECK: @__tsan_memcpy(ptr @dst, ptr %loc, i64 %n)
define void @from_self_referential_local(i64 %n) sanitize_thread {
  %loc = alloca [64 x i8], align 16
  store ptr %loc, ptr %loc, align 16
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %loc, i64 %n, i1 false)
  ret void
}

; CHECK-LABEL: define void @from_escaped_local
; CHECK: @__tsan_memcpy(ptr @dst, ptr %loc, i64 %n)
define void @from_escaped_local(i64 %n) sanitize_thread {
  %loc = alloca [64 x i8], align 16
  call void @ext(ptr %loc)
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %loc, i64 %n, i1 false)
  ret void
}

; Handed on after the copy: another thread may write it once it has it, and
; stock's read record is what would catch a racy one.
; CHECK-LABEL: define void @from_later_escaping_local
; CHECK: @__tsan_memcpy(ptr @dst, ptr %loc, i64 %n)
; CHECK: {{call|invoke}} void @ext(ptr %loc)
define void @from_later_escaping_local(i64 %n) sanitize_thread {
  %loc = alloca [64 x i8], align 16
  store i64 1, ptr %loc, align 16
  call void @llvm.memcpy.p0.p0.i64(ptr @dst, ptr %loc, i64 %n, i1 false)
  br label %later
later:
  call void @ext(ptr %loc)
  ret void
}

; memmove, the same pair.
; CHECK-LABEL: define void @move_from_constant
; ONE: @__tsan_memmove_nosrc(ptr @dst, ptr @cst, i64 %n)
; NOOMIT: @__tsan_memmove_nosrc(ptr @dst, ptr @cst, i64 %n)
; OFF: @__tsan_memmove(ptr @dst, ptr @cst, i64 %n)
define void @move_from_constant(i64 %n) sanitize_thread {
  call void @llvm.memmove.p0.p0.i64(ptr @dst, ptr @cst, i64 %n, i1 false)
  ret void
}

; CHECK-LABEL: define void @move_from_mutable
; CHECK: @__tsan_memmove(ptr @dst, ptr @mut, i64 %n)
define void @move_from_mutable(i64 %n) sanitize_thread {
  call void @llvm.memmove.p0.p0.i64(ptr @dst, ptr @mut, i64 %n, i1 false)
  ret void
}

; Both operands private locals: with escape analysis the existing toggle takes
; the copy first, flag or not; without it, the one-sided call does. Nothing is
; loaded from %a and returned: under the default integer-copy closure that
; would make %a escape, and the toggle would not apply.
; CHECK-LABEL: define void @both_private
; EA: %tsan.interceptors.off{{[0-9]*}} = add i32
; EA: call void @llvm.memcpy
; OFF: %tsan.interceptors.off{{[0-9]*}} = add i32
; OFF: call void @llvm.memcpy
; NOEA: @__tsan_memcpy_nosrc(ptr %a, ptr %b, i64 %n)
define void @both_private(i64 %n) sanitize_thread {
  %a = alloca [64 x i8], align 16
  %b = alloca [64 x i8], align 16
  store i64 1, ptr %b, align 16
  call void @llvm.memcpy.p0.p0.i64(ptr %a, ptr %b, i64 %n, i1 false)
  ret void
}
