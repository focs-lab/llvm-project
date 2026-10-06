; Each copy routine the escape analysis models as a copy, in each direction:
; the source's contents reach the destination, and publishing what the
; destination holds publishes the source's pointee. A swapped direction would
; take the real source for the exempt destination and let it keep the table's
; "does not escape": each negative below then loses the check on l. The
; source is readonly at the call so that the stale-pointee rule, which treats
; every argument without it as written and escapes its pointees, does not
; pass the test on its own.
;
; Relaxation, declared (A29 finding 2): the parent escaped every pointer
; operand of the generic __atomic_exchange and __atomic_compare_exchange
; libcalls, which are not in the TLI table and have no nocapture. They are now
; copies, sound by the libatomic contract (*ret = *mptr, *mptr = *val;
; *obj = *desired on success, *expected = *obj on failure; nothing retained)
; and A4 (the names are reserved). In the form clang emits nothing changes:
; the destination still escapes and its closure brings the rest along. Only
; with a nocapture destination, which clang does not emit, do the copied
; buffers stay local. The four twins at the end pin both.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global ptr null, align 8

declare ptr @strcpy(ptr, ptr)
declare ptr @__strcpy_chk(ptr, ptr, i64)
declare ptr @strncat(ptr, ptr, i64)
declare void @bcopy(ptr, ptr, i64)
declare void @__atomic_exchange(i64, ptr, ptr, ptr, i32)
declare i1 @__atomic_compare_exchange(i64, ptr, ptr, ptr, i32, i32)

; strcpy(t, s): s's contents into t.
define void @strcpy_src_to_dst() sanitize_thread {
; CHECK-LABEL: @strcpy_src_to_dst
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %r = call ptr @strcpy(ptr %t, ptr readonly %s)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; The fortified form _FORTIFY_SOURCE leaves.
define void @strcpy_chk_src_to_dst() sanitize_thread {
; CHECK-LABEL: @strcpy_chk_src_to_dst
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %r = call ptr @__strcpy_chk(ptr %t, ptr readonly %s, i64 8)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; strncat(t, s, n): s's contents appended to t.
define void @strncat_src_to_dst() sanitize_thread {
; CHECK-LABEL: @strncat_src_to_dst
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %r = call ptr @strncat(ptr %t, ptr readonly %s, i64 8)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; bcopy(s, t, n): the source comes first.
define void @bcopy_src_to_dst() sanitize_thread {
; CHECK-LABEL: @bcopy_src_to_dst
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @bcopy(ptr readonly %s, ptr %t, i64 8)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; __atomic_exchange(n, mptr, val, ret): *mptr into *ret.
define void @exchange_mptr_to_ret() sanitize_thread {
; CHECK-LABEL: @exchange_mptr_to_ret
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %m = alloca ptr, align 8
  %val = alloca ptr, align 8
  %ret = alloca ptr, align 8
  store ptr %l, ptr %m, align 8
  call void @__atomic_exchange(i64 8, ptr readonly %m, ptr %val, ptr %ret, i32 5)
  %v = load ptr, ptr %ret, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; __atomic_exchange: *val into *mptr.
define void @exchange_val_to_mptr() sanitize_thread {
; CHECK-LABEL: @exchange_val_to_mptr
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %m = alloca ptr, align 8
  %val = alloca ptr, align 8
  %ret = alloca ptr, align 8
  store ptr %l, ptr %val, align 8
  call void @__atomic_exchange(i64 8, ptr %m, ptr readonly %val, ptr %ret, i32 5)
  %v = load ptr, ptr %m, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; __atomic_compare_exchange(n, obj, expected, desired, ...): *desired into
; *obj on success.
define void @cmpxchg_desired_to_obj() sanitize_thread {
; CHECK-LABEL: @cmpxchg_desired_to_obj
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %o = alloca ptr, align 8
  %e = alloca ptr, align 8
  %d = alloca ptr, align 8
  store ptr %l, ptr %d, align 8
  %ok = call i1 @__atomic_compare_exchange(i64 8, ptr %o, ptr %e, ptr readonly %d, i32 5, i32 5)
  %v = load ptr, ptr %o, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; __atomic_compare_exchange: *obj into *expected on failure.
define void @cmpxchg_obj_to_expected() sanitize_thread {
; CHECK-LABEL: @cmpxchg_obj_to_expected
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %o = alloca ptr, align 8
  %e = alloca ptr, align 8
  %d = alloca ptr, align 8
  store ptr %l, ptr %o, align 8
  %ok = call i1 @__atomic_compare_exchange(i64 8, ptr readonly %o, ptr %e, ptr %d, i32 5, i32 5)
  %v = load ptr, ptr %e, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; The declaration clang emits carries no attributes: the destination
; (ret) escapes as an unknown callee's operand, and its points-to closure
; brings along what was copied into and out of it, so no operand is elided --
; the parent's verdict.
define void @exchange_bare_operands_escape() sanitize_thread {
; CHECK-LABEL: @exchange_bare_operands_escape
; CHECK:       call void @__tsan_write8(ptr %m)
; CHECK:       call void @__tsan_write8(ptr %val)
; CHECK:       ret void
  %m = alloca i64, align 8
  %val = alloca i64, align 8
  %ret = alloca i64, align 8
  call void @__atomic_exchange(i64 8, ptr %m, ptr %val, ptr %ret, i32 5)
  store i64 1, ptr %m, align 8
  store i64 2, ptr %val, align 8
  ret void
}

; The relaxation: with a nocapture destination the copied buffers stay local.
define void @exchange_nocapture_ret_operands_local() sanitize_thread {
; CHECK-LABEL: @exchange_nocapture_ret_operands_local
; CHECK-NOT:   call void @__tsan_write8(ptr %m)
; CHECK-NOT:   call void @__tsan_write8(ptr %val)
; CHECK:       ret void
  %m = alloca i64, align 8
  %val = alloca i64, align 8
  %ret = alloca i64, align 8
  call void @__atomic_exchange(i64 8, ptr %m, ptr %val, ptr nocapture %ret, i32 5)
  store i64 1, ptr %m, align 8
  store i64 2, ptr %val, align 8
  ret void
}

; The compare-exchange as clang declares it: expected escapes and brings obj
; and desired along.
define void @cmpxchg_bare_operands_escape() sanitize_thread {
; CHECK-LABEL: @cmpxchg_bare_operands_escape
; CHECK:       call void @__tsan_write8(ptr %o)
; CHECK:       call void @__tsan_write8(ptr %d)
; CHECK:       ret void
  %o = alloca i64, align 8
  %e = alloca i64, align 8
  %d = alloca i64, align 8
  %ok = call i1 @__atomic_compare_exchange(i64 8, ptr %o, ptr %e, ptr %d, i32 5, i32 5)
  store i64 1, ptr %o, align 8
  store i64 2, ptr %d, align 8
  ret void
}

; The relaxation: with a nocapture expected, obj and desired stay local.
define void @cmpxchg_nocapture_expected_operands_local() sanitize_thread {
; CHECK-LABEL: @cmpxchg_nocapture_expected_operands_local
; CHECK-NOT:   call void @__tsan_write8(ptr %o)
; CHECK-NOT:   call void @__tsan_write8(ptr %d)
; CHECK:       ret void
  %o = alloca i64, align 8
  %e = alloca i64, align 8
  %d = alloca i64, align 8
  %ok = call i1 @__atomic_compare_exchange(i64 8, ptr %o, ptr nocapture %e, ptr %d, i32 5, i32 5)
  store i64 1, ptr %o, align 8
  store i64 2, ptr %d, align 8
  ret void
}
