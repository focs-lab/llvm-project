; A call that may send what it reads through a pointer operand, or the
; operand's value, publishes the object.
; - write(fd, &p, 8) hands p's contents -- &l -- to whoever reads the pipe; a
;   thread that reads it there writes l (shape 60). The library table said
;   write's buffer does not escape and the parameter is readonly, so neither
;   the call rule nor the stale-pointee rule escaped l.
; - printf("%p", &l) sends l's address as text (shape 61); printf's variadic
;   operands were "does not escape" too.
; - __atomic_load(8, &s, &t, 5) copies s's contents into t like memcpy, and
;   was not modelled as a copy: publishing what t holds left l local
;   (shape 62).
; Twins that still elide: a pure reader (strlen), a call that can neither
; write memory, return a value nor unwind, a scanf operand (written, never
; sent), and the copy without the publication. In the copy tests the source is
; readonly at the call to isolate the copy rule: clang declares the generic
; __atomic_* libcalls with no attributes, and there the stale-pointee rule,
; which treats every argument without readonly as written, escapes the
; source's recorded pointees on its own. What that rule cannot see is a
; source filled by a callee: @atomic_load_callee_filled, with no attributes.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global ptr null, align 8
@fmt_p = private unnamed_addr constant [3 x i8] c"%p\00", align 1
@fmt_d = private unnamed_addr constant [3 x i8] c"%d\00", align 1
@in = private unnamed_addr constant [2 x i8] c"7\00", align 1

declare i64 @write(i32, ptr nocapture readonly, i64)
declare i64 @strlen(ptr nocapture readonly)
declare void @send_it(ptr nocapture readonly)
declare void @peek(ptr nocapture) memory(read) nounwind
declare i32 @printf(ptr nocapture readonly, ...)
declare i32 @sscanf(ptr nocapture readonly, ptr nocapture readonly, ...)
declare void @__atomic_load(i64, ptr, ptr, i32)
declare void @__atomic_store(i64, ptr, ptr, i32)
declare void @__atomic_exchange(i64, ptr, ptr, ptr, i32)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memcpy.element.unordered.atomic.p0.p0.i64(ptr, ptr, i64, i32)
declare ptr @malloc(i64) nounwind ; nounwind: a may-unwind call becomes an invoke and %f is renamed

; Shape 60: the slot's contents go down the pipe; the later write to l is
; checked.
define void @write_sends_slot_contents(i32 %fd) sanitize_thread {
; CHECK-LABEL: @write_sends_slot_contents
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  %n = call i64 @write(i32 %fd, ptr %p, i64 8)
  store i32 1, ptr %l, align 4
  ret void
}

; Twin: strlen reads the slot and sends nothing; l stays local.
define void @strlen_reads_slot() sanitize_thread {
; CHECK-LABEL: @strlen_reads_slot
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       ret void
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  %n = call i64 @strlen(ptr %p)
  store i32 1, ptr %l, align 4
  ret void
}

; A declaration outside the library tables, nocapture and readonly: it may
; send what it reads all the same.
define void @unknown_readonly_sends() sanitize_thread {
; CHECK-LABEL: @unknown_readonly_sends
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  call void @send_it(ptr %p)
  store i32 1, ptr %l, align 4
  ret void
}

; Twin: a call that only reads memory, returns nothing and does not unwind
; has nowhere to send it.
define void @readonly_void_nounwind_sends_nothing() sanitize_thread {
; CHECK-LABEL: @readonly_void_nounwind_sends_nothing
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       ret void
  %l = alloca i32, align 4
  %p = alloca ptr, align 8
  store ptr %l, ptr %p, align 8
  call void @peek(ptr %p)
  store i32 1, ptr %l, align 4
  ret void
}

; Shape 61: l's address is printed as text.
define void @printf_p_sends_address() sanitize_thread {
; CHECK-LABEL: @printf_p_sends_address
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %r = call i32 (ptr, ...) @printf(ptr @fmt_p, ptr %l)
  store i32 1, ptr %l, align 4
  ret void
}

; Twin: a scanf operand is written through, never sent.
define void @sscanf_operand_written_only() sanitize_thread {
; CHECK-LABEL: @sscanf_operand_written_only
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       ret void
  %l = alloca i32, align 4
  %r = call i32 (ptr, ptr, ...) @sscanf(ptr @in, ptr @fmt_d, ptr %l)
  store i32 1, ptr %l, align 4
  ret void
}

; Shape 62: __atomic_load copies s's contents into t, and t's contents are
; published.
define void @atomic_load_copies() sanitize_thread {
; CHECK-LABEL: @atomic_load_copies
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @__atomic_load(i64 8, ptr readonly %s, ptr %t, i32 5)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; Twin: the same copy, t's contents kept private.
define void @atomic_load_copies_private() sanitize_thread {
; CHECK-LABEL: @atomic_load_copies_private
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       ret void
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @__atomic_load(i64 8, ptr readonly %s, ptr %t, i32 5)
  %v = load ptr, ptr %t, align 8
  %c = icmp eq ptr %v, null
  store i32 1, ptr %l, align 4
  ret void
}

; Control: memcpy, a copy the analysis already modelled, in the same shape.
define void @memcpy_copies() sanitize_thread {
; CHECK-LABEL: @memcpy_copies
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr %t, ptr %s, i64 8, i1 false)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; __atomic_store copies its third argument's contents into its second.
define void @atomic_store_copies() sanitize_thread {
; CHECK-LABEL: @atomic_store_copies
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @__atomic_store(i64 8, ptr %t, ptr readonly %s, i32 5)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; __atomic_exchange (not in the TLI table) copies its third argument's
; contents into its second. The source is nocapture and readonly at the call to
; isolate the copy rule: without nocapture the call to an unknown declaration
; escapes s by itself (escape-libcall-copy-directions.ll has the bare forms).
define void @atomic_exchange_copies() sanitize_thread {
; CHECK-LABEL: @atomic_exchange_copies
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  %old = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @__atomic_exchange(i64 8, ptr %t, ptr nocapture readonly %s, ptr %old, i32 5)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; A29 finding 1, the -O0 form: a struct GEP keeps a field path, and the call
; reads the whole struct through a pointer to its first member. s.p = &l goes
; down the pipe with s.q; the escape of {s,[0]} alone left l local.
%struct.S = type { ptr, ptr }
define void @write_whole_struct_from_first_field(i32 %fd) sanitize_thread {
; CHECK-LABEL: @write_whole_struct_from_first_field
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca %struct.S, align 8
  %sp = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  store ptr %l, ptr %sp, align 8
  %sq = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 0
  %n = call i64 @write(i32 %fd, ptr %sq, i64 16)
  store i32 1, ptr %l, align 4
  ret void
}

; The same gap on a copy: memcpy from &s.q copies s.p as well, and the
; publication of t's second field publishes l.
define void @memcpy_whole_struct_from_first_field() sanitize_thread {
; CHECK-LABEL: @memcpy_whole_struct_from_first_field
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca %struct.S, align 8
  %t = alloca %struct.S, align 8
  %sp = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  store ptr %l, ptr %sp, align 8
  %sq = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 0
  %tq = getelementptr inbounds %struct.S, ptr %t, i32 0, i32 0
  call void @llvm.memcpy.p0.p0.i64(ptr %tq, ptr %sq, i64 16, i1 false)
  %tp = getelementptr inbounds %struct.S, ptr %t, i32 0, i32 1
  %v = load ptr, ptr %tp, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; A29 finding 6: the element-wise unordered-atomic memcpy copies like memcpy.
define void @element_atomic_memcpy_copies() sanitize_thread {
; CHECK-LABEL: @element_atomic_memcpy_copies
; CHECK:       store ptr %v, ptr @g
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-NEXT:  store i32 1, ptr %l
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @llvm.memcpy.element.unordered.atomic.p0.p0.i64(ptr align 8 %t, ptr align 8 %s, i64 8, i32 8)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; Shape 62 as clang emits it, no attributes: a callee fills o with a fresh
; block and writes it; __atomic_load copies o into t, whose contents are
; published. The block escapes through o, and the callee's write is checked.
define internal void @fill_for_atomic_load(ptr %o) sanitize_thread {
; CHECK-LABEL: @fill_for_atomic_load
; CHECK:       call void @__tsan_write4(ptr %f)
; CHECK-NEXT:  store i32 42, ptr %f
  %f = call ptr @malloc(i64 4)
  store i32 42, ptr %f, align 4
  store ptr %f, ptr %o, align 8
  ret void
}
define void @atomic_load_callee_filled() sanitize_thread {
  %o = alloca ptr, align 8
  %t = alloca ptr, align 8
  call void @fill_for_atomic_load(ptr %o)
  call void @__atomic_load(i64 8, ptr %o, ptr %t, i32 5)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  ret void
}

; Control: the same with memcpy, which was modelled already.
define internal void @fill_for_memcpy(ptr %o) sanitize_thread {
; CHECK-LABEL: @fill_for_memcpy
; CHECK:       call void @__tsan_write4(ptr %f)
; CHECK-NEXT:  store i32 42, ptr %f
  %f = call ptr @malloc(i64 4)
  store i32 42, ptr %f, align 4
  store ptr %f, ptr %o, align 8
  ret void
}
define void @memcpy_callee_filled() sanitize_thread {
  %o = alloca ptr, align 8
  %t = alloca ptr, align 8
  call void @fill_for_memcpy(ptr %o)
  call void @llvm.memcpy.p0.p0.i64(ptr %t, ptr %o, i64 8, i1 false)
  %v = load ptr, ptr %t, align 8
  store ptr %v, ptr @g, align 8
  ret void
}
