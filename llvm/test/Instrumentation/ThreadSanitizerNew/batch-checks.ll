; -tsan-batch-checks: a run of plain accesses in one block, with no call,
; atomic or fence between them, is checked by one call in front of its first
; access. The call runs the fast-path hit test on each member in order and
; returns the first that missed (k if none did); from there the ordinary
; entries run in order, each at its own member's location.
;
; kinds: member j at bits [4j+3:4j], log2 of the size and bit 2 for a read.
; A run whose signature (members in order, r|w and the size in bytes) the
; runtime has an entry of its own for calls __tsan_check_batch_<sig> with the
; addresses alone, e.g. two 4-byte reads __tsan_check_batch_r4r4.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-batch-checks -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-batch-checks -tsan-batch-checks-max=2 -S | FileCheck %s --check-prefix=MAX2
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-batch-checks -tsan-use-active-thread-count -S | FileCheck %s --check-prefix=MT
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-batch-checks -tsan-distinguish-volatile -S | FileCheck %s --check-prefix=VOL
; Under N1b the slow path calls the preserve_most entries with their calling
; convention; an access N1's inline hit test takes is never batched.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-batch-checks -tsan-preserve-most-entries -S | FileCheck %s --check-prefix=PM
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-batch-checks -tsan-inline-hit-test -S | FileCheck %s --check-prefix=N1
; The negative-test control lets runs span calls (and only calls).
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-batch-checks -tsan-batch-checks-unsound-control=span-calls -S 2>&1 | FileCheck %s --check-prefix=CTL

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@a = global i32 0, align 4
@b = global i32 0, align 4
@c = global i32 0, align 4
@d = global i64 0, align 8
@e = global i16 0, align 2
@m = global i64 0, align 8
@v = global <4 x i32> zeroinitializer, align 16
@g8 = global i8 0, align 1
@h8 = global i8 0, align 1
declare void @f() nounwind

; Three members: R4 (6), W4 (2), R4 (6) -> 0x626 = 1574. The accesses stay
; after the call, and the misses fall through the ordinary entries in order.
; Only k (3) means "all hit": the switch fails closed, any other value that is
; not a member's index into the first member's check.
; CHECK-LABEL:   define void @three(
; ON:            %tsan.batch = call preserve_mostcc i32 @__tsan_check_batch3(i64 1574, ptr @a, ptr @b, ptr @c)
; ON-NEXT:       switch i32 %tsan.batch, label %[[M0:.*]] [
; ON-NEXT:         i32 1, label %[[M1:.*]]
; ON-NEXT:         i32 2, label %[[M2:.*]]
; ON-NEXT:         i32 3, label %[[CONT:.*]]
; ON-NEXT:       ], !prof
; ON:          [[M0]]:
; ON-NEXT:       call void @__tsan_read4(ptr @a)
; ON-NEXT:       br label %[[M1]]
; ON:          [[M1]]:
; ON-NEXT:       call void @__tsan_write4(ptr @b)
; ON-NEXT:       br label %[[M2]]
; ON:          [[M2]]:
; ON-NEXT:       call void @__tsan_read4(ptr @c)
; ON-NEXT:       br label %[[CONT]]
; ON:          [[CONT]]:
; ON-NEXT:       %x = load i32, ptr @a
; ON-NEXT:       store i32 %x, ptr @b
; ON-NEXT:       %y = load i32, ptr @c
; ON-NEXT:       call void @__tsan_func_exit()
; OFF-NOT:       __tsan_check_batch
; OFF:           call void @__tsan_read4(ptr @a)
; OFF-NEXT:      %x = load i32, ptr @a
; PM-LABEL:      define void @three(
; PM:            call preserve_mostcc i32 @__tsan_check_batch3(i64 1574, ptr @a, ptr @b, ptr @c)
; PM:            call preserve_mostcc void @__tsan_read4_pm(ptr @a)
; PM:            call preserve_mostcc void @__tsan_write4_pm(ptr @b)
; PM:            call preserve_mostcc void @__tsan_read4_pm(ptr @c)
; N1-LABEL:      define void @three(
; N1-NOT:        __tsan_check_batch
; N1:            ret void
; MAX2:          call preserve_mostcc i32 @__tsan_check_batch2(i64 38, ptr @a, ptr @b)
; MAX2-NOT:      __tsan_check_batch
; MAX2:          call void @__tsan_read4(ptr @c)
; MAX2-NEXT:     %y = load i32, ptr @c
define void @three() sanitize_thread {
entry:
  %x = load i32, ptr @a, align 4
  store i32 %x, ptr @b, align 4
  %y = load i32, ptr @c, align 4
  ret void
}

; A write then a read of the same word: W4 (2), R4 (6) -> 0x62 = 98. The
; read's hit depends on the write having been recorded, which is why the
; entry stops at the first miss.
; CHECK-LABEL:   define void @write_then_read_same(
; ON:            call preserve_mostcc i32 @__tsan_check_batch2(i64 98, ptr @a, ptr @a)
define void @write_then_read_same() sanitize_thread {
entry:
  store i32 1, ptr @a, align 4
  %x = load i32, ptr @a, align 4
  ret void
}

; Mixed sizes: W8 @d (3), R2 @e (1+4=5), W4 @a (2) -> 0x253 = 595.
; CHECK-LABEL:   define void @sizes(
; ON:            call preserve_mostcc i32 @__tsan_check_batch3(i64 595, ptr @d, ptr @e, ptr @a)
define void @sizes() sanitize_thread {
entry:
  store i64 1, ptr @d, align 8
  %x = load i16, ptr @e, align 2
  store i32 2, ptr @a, align 4
  ret void
}

; A call ends a run: two runs of one, no batch. The control spans it.
; CHECK-LABEL:   define void @split_by_call(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_read4(ptr @a)
; ON:            call void @f()
; ON:            call void @__tsan_read4(ptr @b)
; CTL:           warning: -tsan-batch-checks-unsound-control is UNSOUND
; CTL-LABEL:     define void @split_by_call(
; CTL:           call preserve_mostcc i32 @__tsan_check_batch_r4r4(ptr @a, ptr @b)
; CTL:           call void @f()
; CTL-LABEL:     define void @split_by_atomic(
define void @split_by_call() sanitize_thread {
entry:
  %x = load i32, ptr @a, align 4
  call void @f()
  %y = load i32, ptr @b, align 4
  ret void
}

; An unlock between two writes: the second write's check must not move above
; it (it would be stamped with the epoch before the release).
; CHECK-LABEL:   define void @split_by_atomic(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_write4(ptr @a)
; ON:            call void @__tsan_atomic64_store
; ON:            call void @__tsan_write4(ptr @b)
define void @split_by_atomic() sanitize_thread {
entry:
  store i32 1, ptr @a, align 4
  store atomic i64 0, ptr @m release, align 8
  store i32 2, ptr @b, align 4
  ret void
}

; CHECK-LABEL:   define void @split_by_fence(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_write4(ptr @a)
; ON:            call void @__tsan_atomic_thread_fence
; ON:            call void @__tsan_write4(ptr @b)
define void @split_by_fence() sanitize_thread {
entry:
  store i32 1, ptr @a, align 4
  fence release
  store i32 2, ptr @b, align 4
  ret void
}

; A memory intrinsic becomes a call into the runtime (an interceptor, which
; may deliver a signal): it ends the run like any call.
; CHECK-LABEL:   define void @split_by_memcpy(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_write4(ptr @a)
; ON:            call ptr @__tsan_memcpy(
; ON:            call void @__tsan_write4(ptr @b)
define void @split_by_memcpy(ptr %dst, ptr %src) sanitize_thread {
entry:
  store i32 1, ptr @a, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr %dst, ptr %src, i64 16, i1 false)
  store i32 2, ptr @b, align 4
  ret void
}
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

; Inline assembly is a call: it ends the run.
; CHECK-LABEL:   define void @split_by_asm(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_write4(ptr @a)
; ON:            asm sideeffect
; ON:            call void @__tsan_write4(ptr @b)
define void @split_by_asm() sanitize_thread {
entry:
  store i32 1, ptr @a, align 4
  call void asm sideeffect "", "~{memory}"()
  store i32 2, ptr @b, align 4
  ret void
}

; So is a read-modify-write atomic, even a relaxed one.
; CHECK-LABEL:   define void @split_by_rmw(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_write4(ptr @a)
; ON:            call i64 @__tsan_atomic64_fetch_add(
; ON:            call void @__tsan_write4(ptr @b)
define void @split_by_rmw() sanitize_thread {
entry:
  store i32 1, ptr @a, align 4
  %old = atomicrmw add ptr @m, i64 1 monotonic
  store i32 2, ptr @b, align 4
  ret void
}

; A 16-byte access has no batch kind (log2 16 = 4 would read as a 1-byte
; read): it keeps its own check and ends the run.
; CHECK-LABEL:   define void @wide16_ends_run(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_write4(ptr @a)
; ON:            call void @__tsan_write16(ptr @v)
; ON:            call void @__tsan_write4(ptr @b)
define void @wide16_ends_run() sanitize_thread {
entry:
  store i32 1, ptr @a, align 4
  store <4 x i32> zeroinitializer, ptr @v, align 16
  store i32 2, ptr @b, align 4
  ret void
}

; At most four members by default: R4 R4 R4 R8 -> 0x7666 = 30310, then the
; fifth access alone.
; CHECK-LABEL:   define void @five(
; ON:            call preserve_mostcc i32 @__tsan_check_batch4(i64 30310, ptr @a, ptr @b, ptr @c, ptr @d)
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_read2(ptr @e)
define void @five() sanitize_thread {
entry:
  %x1 = load i32, ptr @a, align 4
  %x2 = load i32, ptr @b, align 4
  %x3 = load i32, ptr @c, align 4
  %x4 = load i64, ptr @d, align 8
  %x5 = load i16, ptr @e, align 2
  ret void
}

; One-byte members: R1 (4), W1 (0) -> 0x04. (Two bytes: a read before a
; write of the same byte is dropped before any of this, as in stock.)
; CHECK-LABEL:   define void @bytes(
; ON:            call preserve_mostcc i32 @__tsan_check_batch2(i64 4, ptr @g8, ptr @h8)
define void @bytes() sanitize_thread {
entry:
  %x = load i8, ptr @g8, align 1
  store i8 1, ptr @h8, align 1
  ret void
}

; An under-aligned access keeps its own (unaligned) check and ends the run.
; CHECK-LABEL:   define void @unaligned_ends_run(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_read4(ptr @a)
; ON:            call void @__tsan_unaligned_read4(ptr %p)
; ON:            call void @__tsan_read4(ptr @b)
define void @unaligned_ends_run(ptr %p) sanitize_thread {
entry:
  %x = load i32, ptr @a, align 4
  %u = load i32, ptr %p, align 1
  %y = load i32, ptr @b, align 4
  ret void
}

; The second member's address is computed after the first access, from values
; that exist before it: the GEP is rebuilt in front of the call.
; CHECK-LABEL:   define void @addr_rebuilt(
; ON:            %q.tsan.b = getelementptr inbounds i32, ptr %p, i64 1
; ON-NEXT:       call preserve_mostcc i32 @__tsan_check_batch_r4r4(ptr %p, ptr %q.tsan.b)
; ON:            %x = load i32, ptr %p
; ON-NEXT:       %q = getelementptr inbounds i32, ptr %p, i64 1
; ON-NEXT:       %y = load i32, ptr %q
define void @addr_rebuilt(ptr %p) sanitize_thread {
entry:
  %x = load i32, ptr %p, align 4
  %q = getelementptr inbounds i32, ptr %p, i64 1
  %y = load i32, ptr %q, align 4
  ret void
}

; Pointer chasing: the second member's address is the first member's value,
; which does not exist before the run. No batch.
; CHECK-LABEL:   define void @addr_from_load(
; ON-NOT:        __tsan_check_batch
; ON:            call void @__tsan_read8(ptr %pp)
; ON:            call void @__tsan_write4(ptr %q)
define void @addr_from_load(ptr %pp) sanitize_thread {
entry:
  %q = load ptr, ptr %pp, align 8
  store i32 1, ptr %q, align 4
  ret void
}

; Volatile accesses are plain unless -tsan-distinguish-volatile, where they
; keep their own entries and end the run.
; CHECK-LABEL:   define void @volatile_members(
; ON:            call preserve_mostcc i32 @__tsan_check_batch_r4r4(ptr @a, ptr @b)
; VOL-LABEL:     define void @volatile_members(
; VOL-NOT:       __tsan_check_batch
; VOL:           call void @__tsan_volatile_read4(ptr @a)
; VOL:           call void @__tsan_volatile_read4(ptr @b)
; VOL-LABEL:     define void @thread_count_guard(
define void @volatile_members() sanitize_thread {
entry:
  %x = load volatile i32, ptr @a, align 4
  %y = load volatile i32, ptr @b, align 4
  ret void
}

; Under the thread-count guard, the batch and its slow path sit inside it, and
; both arms join before the run's first access.
; MT-LABEL:      define void @thread_count_guard(
; MT:            %tsan.mt = icmp ugt i32 %tsan.active_thread_count, 1
; MT-NEXT:       br i1 %tsan.mt, label %[[THEN:.*]], label %[[ELSE:.*]]
; MT:          {{^}}[[THEN]]:
; MT-NEXT:       %tsan.batch = call preserve_mostcc i32 @__tsan_check_batch2(i64 38, ptr @a, ptr @b)
; MT:          {{^}}.split:
; MT-NEXT:       br label %[[JOIN:.*]]
; MT:          {{^}}[[ELSE]]:
; MT-NEXT:       br label %[[JOIN]]
; MT:          {{^}}[[JOIN]]:
; MT-NEXT:       %x = load i32, ptr @a
; MT-NEXT:       store i32 %x, ptr @b
define void @thread_count_guard() sanitize_thread {
entry:
  %x = load i32, ptr @a, align 4
  store i32 %x, ptr @b, align 4
  ret void
}

; The declarations: preserve_most and nonlazybind, for the generic entries and
; for a signature the runtime has an entry of its own for.
; ON: declare preserve_mostcc i32 @__tsan_check_batch2(i64, ptr, ptr) [[ATTR:#[0-9]+]]
; ON: declare preserve_mostcc i32 @__tsan_check_batch_r4r4(ptr, ptr) [[ATTR]]
; ON: attributes [[ATTR]] = { {{.*}}nonlazybind{{.*}} }
