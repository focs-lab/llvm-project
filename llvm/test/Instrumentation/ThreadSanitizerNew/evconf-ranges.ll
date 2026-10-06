; -tsan-evconf-ranges: with -tsan-evconf-spec, a memory intrinsic whose
; destination comes only from an owner-buffer field (conn.rbuf at 168, rcurr at
; 176) is checked only while the guard says a hand-off path may be active;
; otherwise it runs with the interceptors toggled off, so that neither the pass
; nor the libc interceptor checks it. The length must be a constant that stays
; inside the object a GEP's type names (%struct.r, 64 bytes, here an element
; of the buffer). A source the spec does not cover, or whose range does not
; stay inside its type, keeps its read range. The intrinsic on the fast path
; is not visited again: that path calls nothing of the runtime's. Cases, each
; with a twin that keeps today's checked call:
;   memset_covered / memset_other   a memset of rb[i]; of a pointer argument
;   memset_trimmed / memset_long    56 bytes 8 into rb[i] (DSE's shape); 64 bytes
;                                   8 into it, past the element's end
;   memset_untyped                  64 bytes at the field's pointer itself: no type
;   memset_varlen                   a covered memset of variable length
;   memcpy_src_global               rb[i] <- a global: the source's read range stays
;   memcpy_both / memcpy_src_untyped  rb[i] <- rc[j]: nothing checked when
;                                   skipped; rb[i] <- rc itself: its read range stays
;   memmove_covered                 a memmove between two typed elements
;   memset_phi / memset_phi_typed   a phi of rb[i] and a global: not covered; a
;                                   phi of two elements: covered (LCSSA's shape)
;   memset_volatile                 a volatile memset: not covered
;   memset_phi_mixed / memset_select_mixed  a phi or select of rb[i] and rb
;                                   itself, both covered, one untyped: not skipped
;   memset_over1 / memset_long0     57 bytes 8 into rb[i]; 128 bytes at rb[i]
;   memcpy_src_past                 rb[i] <- 64 bytes 8 into rc[j]: the source's
;                                   read range stays
;   memset_typed_uncovered / memcpy_src_typed_uncovered / memset_phi_typed_uncovered
;                                   typed but not covered (from an argument): the
;                                   coverage check alone refuses them (A46c L1)
;   memset_phi_mixed_rev / memset_select_mixed_rev  the mixed merges, operands
;                                   in the other order
;   two_in_block                    (with EA) a covered memset, then in the same
;                                   block one on a local that EA toggles: EA's
;                                   verdict is taken before the split (A46b DL2)
;   loop_lend                       (with LoopInfo from the dominance analysis)
;                                   a loop whose covered read is followed, in a
;                                   branch, by a covered memset and the lend:
;                                   the read's guard stays in the loop
;   memmove_varlen / memcpy_varlen_src_arg  rb <- rc, n bytes (try_read_network's
;                                   shape); rb <- an argument, n bytes: checked
;                                   as today, the length being variable
; Without -tsan-evconf-ranges, or without the spec, nothing changes.
; With -tsan-evconf-ranges-in-bounds (prefix IB) the length may be anything:
; IN-BOUNDS keeps a range through a covered pointer inside the allocation the
; covered field points into. Every covered destination is then guarded, its
; covered source skipped with it (memcpy_src_untyped, memcpy_src_past,
; memmove_varlen), and only an uncovered one keeps its read range of the same
; length (memcpy_src_global, memcpy_src_typed_uncovered, memcpy_varlen_src_arg);
; an uncovered destination stays as it was. The flag alone changes nothing.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-ranges -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-ranges -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-ranges -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-ranges -tsan-ea-toggle-without-summary -tsan-use-dominance-analysis -S | FileCheck %s --check-prefix=DOM
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-ranges -tsan-evconf-ranges-in-bounds -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefix=IB
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-ranges-in-bounds -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/main.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-ranges -tsan-ea-toggle-without-summary -tsan-use-escape-analysis-global -tsan-ea-integer-copies-escape=false -S | FileCheck %s --check-prefix=EAR

; ON-LABEL: define void @memset_covered(
; ON:       load atomic i32, ptr @__tsan_evconf_latch acquire
; ON:       br i1 {{.*}}, label %[[THEN:.*]], label %[[ELSE:.*]], !prof
; ON:       [[THEN]]:
; ON-NEXT:  call ptr @__tsan_memset(ptr %e, i32 0, i64 64)
; ON:       [[ELSE]]:
; ON-NOT:   {{call .* @__tsan_[a-z0-9_]+\(}}
; ON:       %tsan.interceptors.off = add i32 {{.*}}, 1
; ON-NEXT:  store i32 %tsan.interceptors.off
; ON-NEXT:  call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 false), !tsan.evconf
; ON-NOT:   {{call .* @__tsan_[a-z0-9_]+\(}}
; ON:       %tsan.interceptors.on = sub i32 {{.*}}, 1
; ON-NOT:   {{call .* @__tsan_[a-z0-9_]+\(}}
; ON:       br label
; OFF-LABEL: define void @memset_covered(
; OFF-NOT:  __tsan_evconf_latch
; OFF-NOT:  tsan.interceptors
; OFF:      call ptr @__tsan_memset(ptr %e, i32 0, i64 64)

; CHECK-LABEL: define void @memset_other(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; ON-LABEL: define void @memset_trimmed(
; ON:       call ptr @__tsan_memset(ptr %e8, i32 0, i64 56)
; ON:       call void @llvm.memset.p0.i64(ptr %e8, i8 0, i64 56, i1 false), !tsan.evconf

; CHECK-LABEL: define void @memset_long(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %e8, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memset_untyped(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %rb, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memset_varlen(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %e, i32 0, i64 %n)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; ON-LABEL: define void @memcpy_src_global(
; ON:       call ptr @__tsan_memcpy(ptr %e, ptr @g, i64 16)
; ON:       call void @__tsan_read_range(ptr @g, i64 16)
; ON:       %tsan.interceptors.off =
; ON:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr @g, i64 16, i1 false), !tsan.evconf

; ON-LABEL: define void @memcpy_both(
; ON:       call ptr @__tsan_memcpy(ptr %e, ptr %f, i64 16)
; ON-NOT:   __tsan_read_range
; ON:       %tsan.interceptors.off =
; ON:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false), !tsan.evconf

; ON-LABEL: define void @memcpy_src_untyped(
; ON:       call ptr @__tsan_memcpy(ptr %e, ptr %rc, i64 16)
; ON:       call void @__tsan_read_range(ptr %rc, i64 16)
; ON:       %tsan.interceptors.off =
; ON:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %rc, i64 16, i1 false), !tsan.evconf

; CHECK-LABEL: define void @memmove_varlen(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memmove(ptr %rb, ptr %rc, i64 %n)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memcpy_varlen_src_arg(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memcpy(ptr %rb, ptr %s, i64 %n)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; ON-LABEL: define void @memmove_covered(
; ON:       call ptr @__tsan_memmove(ptr %e, ptr %f, i64 16)
; ON:       call void @llvm.memmove.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false), !tsan.evconf

; CHECK-LABEL: define void @memset_phi(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; ON-LABEL: define void @memset_phi_typed(
; ON:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; ON:       call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false), !tsan.evconf

; CHECK-LABEL: define void @memset_volatile(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %e, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memset_phi_mixed(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memset_select_mixed(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memset_over1(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %e8, i32 0, i64 57)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memset_long0(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %e, i32 0, i64 128)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; ON-LABEL: define void @memcpy_src_past(
; ON:       call ptr @__tsan_memcpy(ptr %e, ptr %f8, i64 64)
; ON:       call void @__tsan_read_range(ptr %f8, i64 64)
; ON:       %tsan.interceptors.off =
; ON:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f8, i64 64, i1 false), !tsan.evconf

; CHECK-LABEL: define void @memset_typed_uncovered(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %e, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; ON-LABEL: define void @memcpy_src_typed_uncovered(
; ON:       call ptr @__tsan_memcpy(ptr %e, ptr %f, i64 16)
; ON:       call void @__tsan_read_range(ptr %f, i64 16)
; ON:       %tsan.interceptors.off =
; ON:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false), !tsan.evconf

; CHECK-LABEL: define void @memset_phi_typed_uncovered(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %q, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memset_phi_mixed_rev(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; CHECK-LABEL: define void @memset_select_mixed_rev(
; CHECK-NOT:   tsan.interceptors
; CHECK:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; CHECK-NOT:   tsan.interceptors
; CHECK:       ret void

; EAR-LABEL: define i64 @two_in_block(
; EAR:       call ptr @__tsan_memset(ptr %e, i32 0, i64 64)
; EAR:       call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 false), !tsan.evconf
; EAR:       %tsan.interceptors.off{{[0-9]*}} = add i32
; EAR-NEXT:  store i32
; EAR-NEXT:  call void @llvm.memset.p0.i64(ptr %a, i8 1, i64 16, i1 false){{$}}

; The read of rb[i] is covered, and its loop holds the memset and the lend: the
; guard is read in the loop at the access, not once in the entry block.
; DOM-LABEL: define void @loop_lend(
; DOM:       entry:
; DOM-NOT:   __tsan_evconf_latch
; DOM:       loop:
; DOM:       load atomic i32, ptr @__tsan_evconf_latch acquire
; DOM:       call void @__tsan_read1(ptr %q)
; DOM:       load i8, ptr %q
; DOM:       call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 false), !tsan.evconf
; DOM:       {{call|invoke}} void @logger_add_watcher()


; In-bounds (IB): every covered destination is guarded, whatever its length.
; IB-LABEL: define void @memset_covered(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_other(
; IB-NOT:   tsan.interceptors
; IB:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; IB-NOT:   tsan.interceptors
; IB:       ret void

; IB-LABEL: define void @memset_trimmed(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %e8, i8 0, i64 56, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_long(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %e8, i8 0, i64 64, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_untyped(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %rb, i8 0, i64 64, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_varlen(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 %n, i1 false), !tsan.evconf

; IB-LABEL: define void @memcpy_src_global(
; IB:       call void @__tsan_read_range(ptr @g, i64 16)
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr @g, i64 16, i1 false), !tsan.evconf

; IB-LABEL: define void @memcpy_both(
; IB-NOT:   __tsan_read_range
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false), !tsan.evconf

; IB-LABEL: define void @memcpy_src_untyped(
; IB-NOT:   __tsan_read_range
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %rc, i64 16, i1 false), !tsan.evconf

; IB-LABEL: define void @memmove_varlen(
; IB-NOT:   __tsan_read_range
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memmove.p0.p0.i64(ptr %rb, ptr %rc, i64 %n, i1 false), !tsan.evconf

; IB-LABEL: define void @memcpy_varlen_src_arg(
; IB:       call void @__tsan_read_range(ptr %s, i64 %n)
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memcpy.p0.p0.i64(ptr %rb, ptr %s, i64 %n, i1 false), !tsan.evconf

; IB-LABEL: define void @memmove_covered(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memmove.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_phi(
; IB-NOT:   tsan.interceptors
; IB:       call ptr @__tsan_memset(ptr %p, i32 0, i64 64)
; IB-NOT:   tsan.interceptors
; IB:       ret void

; IB-LABEL: define void @memset_phi_typed(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_volatile(
; IB-NOT:   tsan.interceptors
; IB:       call ptr @__tsan_memset(ptr %e, i32 0, i64 64)
; IB-NOT:   tsan.interceptors
; IB:       ret void

; IB-LABEL: define void @memset_phi_mixed(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_select_mixed(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_over1(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %e8, i8 0, i64 57, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_long0(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 128, i1 false), !tsan.evconf

; IB-LABEL: define void @memcpy_src_past(
; IB-NOT:   __tsan_read_range
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f8, i64 64, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_typed_uncovered(
; IB-NOT:   tsan.interceptors
; IB:       call ptr @__tsan_memset(ptr %e, i32 0, i64 64)
; IB-NOT:   tsan.interceptors
; IB:       ret void

; IB-LABEL: define void @memcpy_src_typed_uncovered(
; IB:       call void @__tsan_read_range(ptr %f, i64 16)
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_phi_typed_uncovered(
; IB-NOT:   tsan.interceptors
; IB:       call ptr @__tsan_memset(ptr %q, i32 0, i64 64)
; IB-NOT:   tsan.interceptors
; IB:       ret void

; IB-LABEL: define void @memset_phi_mixed_rev(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false), !tsan.evconf

; IB-LABEL: define void @memset_select_mixed_rev(
; IB:       %tsan.interceptors.off =
; IB:       call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false), !tsan.evconf

;--- spec.txt
# memcached-shaped spec
struct conn
field 168
field 176
guard-zero settings 228 4
guard-null ext_storage
latch logger_add_watcher

;--- main.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.r = type { ptr, ptr, [48 x i8] }

@g = global [16 x i8] zeroinitializer
@settings = global [256 x i8] zeroinitializer
@ext_storage = global ptr null
@__tsan_evconf_latch = weak global i32 0, align 4

declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)
declare void @logger_add_watcher()

define void @memset_covered(ptr %c, i64 %i) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_other(ptr %p) sanitize_thread {
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_trimmed(ptr %c, i64 %i) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %e8 = getelementptr inbounds i8, ptr %e, i64 8
  call void @llvm.memset.p0.i64(ptr %e8, i8 0, i64 56, i1 false)
  ret void
}

define void @memset_long(ptr %c, i64 %i) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %e8 = getelementptr inbounds i8, ptr %e, i64 8
  call void @llvm.memset.p0.i64(ptr %e8, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_untyped(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  call void @llvm.memset.p0.i64(ptr %rb, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_varlen(ptr %c, i64 %i, i64 %n) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 %n, i1 false)
  ret void
}

define void @memcpy_src_global(ptr %c, i64 %i) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr @g, i64 16, i1 false)
  ret void
}

define void @memcpy_both(ptr %c, i64 %i, i64 %j) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %rcp = getelementptr inbounds i8, ptr %c, i64 176
  %rc = load ptr, ptr %rcp, align 8, !tbaa !5
  %f = getelementptr inbounds %struct.r, ptr %rc, i64 %j
  call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false)
  ret void
}

define void @memcpy_src_untyped(ptr %c, i64 %i) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %rcp = getelementptr inbounds i8, ptr %c, i64 176
  %rc = load ptr, ptr %rcp, align 8, !tbaa !5
  call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %rc, i64 16, i1 false)
  ret void
}

define void @memmove_varlen(ptr %c, i64 %n) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %rcp = getelementptr inbounds i8, ptr %c, i64 176
  %rc = load ptr, ptr %rcp, align 8, !tbaa !5
  call void @llvm.memmove.p0.p0.i64(ptr %rb, ptr %rc, i64 %n, i1 false)
  ret void
}

define void @memcpy_varlen_src_arg(ptr %c, ptr %s, i64 %n) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  call void @llvm.memcpy.p0.p0.i64(ptr %rb, ptr %s, i64 %n, i1 false)
  ret void
}

define void @memmove_covered(ptr %c, i64 %i, i64 %j) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %rcp = getelementptr inbounds i8, ptr %c, i64 176
  %rc = load ptr, ptr %rcp, align 8, !tbaa !5
  %f = getelementptr inbounds %struct.r, ptr %rc, i64 %j
  call void @llvm.memmove.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false)
  ret void
}

define void @memset_phi(ptr %c, i64 %i, i1 %b) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  br i1 %b, label %a, label %join
a:
  br label %join
join:
  %p = phi ptr [ %e, %entry ], [ @g, %a ]
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_phi_typed(ptr %c, i64 %i, i1 %b) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  br i1 %b, label %a, label %join
a:
  %e1 = getelementptr inbounds %struct.r, ptr %rb, i64 1
  br label %join
join:
  %p = phi ptr [ %e, %entry ], [ %e1, %a ]
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_volatile(ptr %c, i64 %i) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 true)
  ret void
}

define void @memset_phi_mixed(ptr %c, i64 %i, i1 %b) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  br i1 %b, label %a, label %join
a:
  br label %join
join:
  %p = phi ptr [ %e, %entry ], [ %rb, %a ]
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_select_mixed(ptr %c, i64 %i, i1 %b) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %p = select i1 %b, ptr %e, ptr %rb
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_over1(ptr %c, i64 %i) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %e8 = getelementptr inbounds i8, ptr %e, i64 8
  call void @llvm.memset.p0.i64(ptr %e8, i8 0, i64 57, i1 false)
  ret void
}

define void @memset_long0(ptr %c, i64 %i) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 128, i1 false)
  ret void
}

define void @memcpy_src_past(ptr %c, i64 %i, i64 %j) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %rcp = getelementptr inbounds i8, ptr %c, i64 176
  %rc = load ptr, ptr %rcp, align 8, !tbaa !5
  %f = getelementptr inbounds %struct.r, ptr %rc, i64 %j
  %f8 = getelementptr inbounds i8, ptr %f, i64 8
  call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f8, i64 64, i1 false)
  ret void
}

define void @memset_typed_uncovered(ptr %p, i64 %i) sanitize_thread {
  %e = getelementptr inbounds %struct.r, ptr %p, i64 %i
  call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 false)
  ret void
}

define void @memcpy_src_typed_uncovered(ptr %c, ptr %p, i64 %i, i64 %j) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %f = getelementptr inbounds %struct.r, ptr %p, i64 %j
  call void @llvm.memcpy.p0.p0.i64(ptr %e, ptr %f, i64 16, i1 false)
  ret void
}

define void @memset_phi_typed_uncovered(ptr %c, ptr %p, i64 %i, i1 %b) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  br i1 %b, label %a, label %join
a:
  %u = getelementptr inbounds %struct.r, ptr %p, i64 %i
  br label %join
join:
  %q = phi ptr [ %e, %entry ], [ %u, %a ]
  call void @llvm.memset.p0.i64(ptr %q, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_phi_mixed_rev(ptr %c, i64 %i, i1 %b) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  br i1 %b, label %a, label %join
a:
  br label %join
join:
  %p = phi ptr [ %rb, %entry ], [ %e, %a ]
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false)
  ret void
}

define void @memset_select_mixed_rev(ptr %c, i64 %i, i1 %b) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  %p = select i1 %b, ptr %rb, ptr %e
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 64, i1 false)
  ret void
}

define i64 @two_in_block(ptr %c, i64 %i) sanitize_thread {
  %a = alloca [16 x i8], align 8
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 %i
  call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 false)
  call void @llvm.memset.p0.i64(ptr %a, i8 1, i64 16, i1 false)
  %v = load i64, ptr %a, align 8
  ret i64 %v
}

define void @loop_lend(ptr %c, i64 %n) sanitize_thread {
entry:
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  %e = getelementptr inbounds %struct.r, ptr %rb, i64 1
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %latch ]
  %q = getelementptr inbounds i8, ptr %rb, i64 %i
  %v = load i8, ptr %q, align 1, !tbaa !7
  %hit = icmp eq i8 %v, 76
  br i1 %hit, label %lend, label %latch
lend:
  call void @llvm.memset.p0.i64(ptr %e, i8 0, i64 64, i1 false)
  call void @logger_add_watcher()
  br label %latch
latch:
  %i.next = add i64 %i, 1
  %done = icmp eq i64 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168, !2, i64 176}
!4 = !{!3, !2, i64 168}
!5 = !{!3, !2, i64 176}
!7 = !{!1, !1, i64 0}
