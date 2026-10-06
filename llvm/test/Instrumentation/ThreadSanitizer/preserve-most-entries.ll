; -tsan-preserve-most-entries: plain and unaligned reads and writes call the
; __tsan_*_pm entries with the preserve_most convention, on the declaration and
; on the call. Volatile, compound and atomic accesses keep their entries. Without
; the flag the stock entries are called with the C convention.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-preserve-most-entries -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -S | FileCheck %s --check-prefixes=CHECK,OFF --implicit-check-not=_pm
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-preserve-most-entries -tsan-distinguish-volatile -tsan-compound-read-before-write -S | FileCheck %s --check-prefix=KEEP

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g1 = global i8 0, align 1
@g4 = global i32 0, align 4
@g8 = global i64 0, align 8
@v16 = global <4 x i32> zeroinitializer, align 16
@u = global [32 x i8] zeroinitializer, align 16

; CHECK-LABEL: @aligned(
; ON:         call preserve_mostcc void @__tsan_read1_pm(ptr @g1)
; ON:         call preserve_mostcc void @__tsan_read4_pm(ptr @g4)
; ON:         call preserve_mostcc void @__tsan_write8_pm(ptr @g8)
; ON:         call preserve_mostcc void @__tsan_read16_pm(ptr @v16)
; OFF:        call void @__tsan_read1(ptr @g1)
; OFF:        call void @__tsan_read4(ptr @g4)
; OFF:        call void @__tsan_write8(ptr @g8)
; OFF:        call void @__tsan_read16(ptr @v16)
; CHECK:      ret void
define void @aligned() sanitize_thread {
  %a = load i8, ptr @g1, align 1
  %b = load i32, ptr @g4, align 4
  store i64 1, ptr @g8, align 8
  %c = load <4 x i32>, ptr @v16, align 16
  ret void
}

; CHECK-LABEL: @unaligned(
; ON:         call preserve_mostcc void @__tsan_unaligned_read4_pm(ptr getelementptr inbounds (i8, ptr @u, i64 6))
; ON:         call preserve_mostcc void @__tsan_unaligned_write8_pm(ptr getelementptr inbounds (i8, ptr @u, i64 9))
; OFF:        call void @__tsan_unaligned_read4(ptr getelementptr inbounds (i8, ptr @u, i64 6))
; OFF:        call void @__tsan_unaligned_write8(ptr getelementptr inbounds (i8, ptr @u, i64 9))
; CHECK:      ret void
define void @unaligned() sanitize_thread {
  %a = load i32, ptr getelementptr inbounds (i8, ptr @u, i64 6), align 2
  store i64 1, ptr getelementptr inbounds (i8, ptr @u, i64 9), align 1
  ret void
}

; Atomics keep their entries under either setting.
; CHECK-LABEL: @atomic(
; CHECK:      call i32 @__tsan_atomic32_load(
; CHECK-NOT:  _pm
; CHECK:      ret void
define void @atomic() sanitize_thread {
  %a = load atomic i32, ptr @g4 acquire, align 4
  ret void
}

; Volatile and compound accesses keep their C-convention entries.
; KEEP-LABEL: @volatile_and_compound(
; KEEP:       call void @__tsan_volatile_read4(ptr @g4)
; KEEP:       call void @__tsan_read_write8(ptr @g8)
; KEEP-NOT:   _pm
; KEEP:       ret void
define void @volatile_and_compound() sanitize_thread {
  %a = load volatile i32, ptr @g4, align 4
  %b = load i64, ptr @g8, align 8
  %c = add i64 %b, 1
  store i64 %c, ptr @g8, align 8
  ret void
}

; The entries are bound at load time (nonlazybind): a lazy PLT binding would
; run the dynamic linker's resolver, which clobbers R10, on the first call. In
; PIC code the call then goes through the GOT (LLVM's own CodeGen tests cover
; that lowering).
; ON-DAG:     declare preserve_mostcc void @__tsan_read4_pm(ptr) [[PM:#[0-9]+]]
; ON-DAG:     attributes [[PM]] = { {{.*}}nonlazybind{{.*}} }
; ON-DAG:     declare preserve_mostcc void @__tsan_write8_pm(ptr)
; ON-DAG:     declare preserve_mostcc void @__tsan_unaligned_read4_pm(ptr)
; OFF-DAG:    declare void @__tsan_read4(ptr)
