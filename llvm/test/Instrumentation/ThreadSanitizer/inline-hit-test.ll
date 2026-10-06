; -tsan-inline-hit-test: for a plain aligned 1-8 byte access the pass emits the
; runtime's fast-path hit test (ContainsSameAccess) inline and calls
; __tsan_{read,write}N_miss2(thr, addr, shadow, cur) only on a miss. Every other
; access keeps its call; without the flag, or on another target, nothing changes.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-distinguish-volatile -S | FileCheck %s --check-prefix=VOL
; RUN: sed -e 's/x86_64-unknown-linux-gnu/aarch64-unknown-linux-gnu/' %s | opt -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -S | FileCheck %s --check-prefix=OTHER
; A pass after instrumentation (LTO's GVN) must not reuse one test's shadow cells
; or fast state for a later test: load PRE would merge them into a phi.
; RUN: opt < %s -passes='module(tsan-module),function(tsan),function(gvn)' -tsan-inline-hit-test -S | FileCheck %s --check-prefix=GVN --implicit-check-not='phi <4 x i32>'

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g4 = global i32 0, align 4
@g8 = global i64 0, align 8
@g1 = global i8 0, align 1
@g2 = global i16 0, align 2
@v16 = global <4 x i32> zeroinitializer, align 16
@u = global [16 x i8] zeroinitializer, align 16

; ON: @__tsan_thread_placeholder = external thread_local(initialexec) global [0 x i8]

; A read: the thread pointer at byte 40 of the placeholder, its fast state (a
; volatile load: a synchronous signal's handler may release between two tests),
; the shadow cell, the access word with the read bit, the cells (a volatile load:
; other threads change them at any time), the read predicate
; (slot | read bit == word, or the rodata marker), and the cold miss call.
; CHECK-LABEL: @read4(
; ON:         [[TP:%.*]] = call ptr @llvm.threadlocal.address.p0(ptr @__tsan_thread_placeholder)
; ON:         [[THR:%.*]] = load ptr, ptr {{.*}}!nosanitize
; ON:         [[FS:%.*]] = load volatile i32, ptr [[THR]], {{.*}}!nosanitize
; ON:         and i64 {{.*}}, -123145302310920
; ON:         shl i64
; ON:         add i64 {{.*}}, 17592186044416
; ON:         or i32 {{.*}}, 1073741824
; ON:         [[CELLS:%.*]] = load volatile <4 x i32>, ptr [[SH:%.*]], align 16, !nosanitize
; ON:         or <4 x i32> [[CELLS]], {{splat \(i32 1073741824\)|<i32 1073741824, i32 1073741824, i32 1073741824, i32 1073741824>}}
; ON:         icmp eq <4 x i32> [[CELLS]], {{splat \(i32 1073741824\)|<i32 1073741824, i32 1073741824, i32 1073741824, i32 1073741824>}}
; ON:         bitcast <4 x i1> {{.*}} to i4
; ON:         br i1 {{.*}}, !prof
; ON:         call void @__tsan_read4_miss2(ptr [[THR]], ptr @g4, ptr [[SH]], i32
; ON-NOT:     call void @__tsan_read4(
; OFF:        call void @__tsan_read4(ptr @g4)
; CHECK:      load i32, ptr @g4
define i32 @read4() sanitize_thread {
  %v = load i32, ptr @g4, align 4
  ret i32 %v
}

; A write: no read bit, and only the exact-match predicate.
; CHECK-LABEL: @write8(
; ON:         load volatile <4 x i32>
; ON-NOT:     1073741824
; ON:         icmp eq <4 x i32>
; ON:         call void @__tsan_write8_miss2(
; OFF:        call void @__tsan_write8(ptr @g8)
; CHECK:      store i64 1, ptr @g8
define void @write8() sanitize_thread {
  store i64 1, ptr @g8, align 8
  ret void
}

; CHECK-LABEL: @read1_write2(
; ON:         call void @__tsan_read1_miss2(
; ON:         call void @__tsan_write2_miss2(
; OFF:        call void @__tsan_read1(ptr @g1)
; OFF:        call void @__tsan_write2(ptr @g2)
define void @read1_write2() sanitize_thread {
  %v = load i8, ptr @g1, align 1
  store i16 3, ptr @g2, align 2
  ret void
}

; Out of scope: 16 bytes (two granules possible), unaligned, atomics.
; CHECK-LABEL: @out_of_scope(
; ON-NOT:     _miss2
; CHECK:      call void @__tsan_read16(ptr @v16)
; CHECK:      call void @__tsan_unaligned_read4(
; CHECK:      call i32 @__tsan_atomic32_load(
; CHECK:      ret void
define void @out_of_scope() sanitize_thread {
  %a = load <4 x i32>, ptr @v16, align 16
  %b = load i32, ptr getelementptr inbounds (i8, ptr @u, i64 6), align 1
  %c = load atomic i32, ptr @g4 acquire, align 4
  ret void
}

; Volatile accesses keep their own entries when volatile is distinguished.
; VOL-LABEL: @volatile_read(
; VOL-NOT:    _miss2
; VOL:        call void @__tsan_volatile_read4(ptr @g4)
define i32 @volatile_read() sanitize_thread {
  %v = load volatile i32, ptr @g4, align 4
  ret i32 %v
}

; Another target: the flag does nothing.
; OTHER-LABEL: @read4(
; OTHER-NOT:  _miss2
; OTHER:      call void @__tsan_read4(ptr @g4)

; Two tests of one granule with nothing between them: after GVN each still reads
; the fast state and the cells itself (no phi of the first test's cells, checked
; for the whole RUN).
; GVN-LABEL: @two_reads(
; GVN:         load volatile i32, ptr %tsan.thr{{[0-9]*}}
; GVN:         load volatile <4 x i32>
; GVN:         call void @__tsan_read4_miss2(
; GVN:         load volatile i32, ptr %tsan.thr{{[0-9]*}}
; GVN:         load volatile <4 x i32>
; GVN:         call void @__tsan_read4_miss2(
; GVN:         ret i32
define i32 @two_reads() sanitize_thread {
  %a = load i32, ptr @g4, align 4
  %b = load i32, ptr @g4, align 4
  %s = add i32 %a, %b
  ret i32 %s
}
