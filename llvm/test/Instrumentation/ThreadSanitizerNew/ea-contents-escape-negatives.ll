; -tsan-ea-contents-escape: the negatives of audit A33, each with its twin (the
; same shape differing in one thing, where the flag does elide). A negative's
; check must stay in every configuration (CHECK); a twin's goes with the flag
; (ON-NOT) and stays without it (OFF).
;   top_contents / _ev  an unresolved operand (inttoptr of masked arithmetic;
;                    extractvalue) passed to a CONTENTS-only readonly parameter
;                    must not turn "everything escaped" into "nothing" (H1);
;                    twin: the resolved operand.
;   field_erased / field_swallowed / field_two_blocks   a field published by
;                    address, and what the object holds published by value, at
;                    -O0 (typed GEPs): the field stays checked (H2); twin: no
;                    field published.
;   cycle            O holds &P, P holds &O; twin: P holds something else.
;   interior         arr holds a pointer into itself; twin: into another object.
;   loaded_operand   the operand is itself loaded (R -> S -> l): S and l stay;
;                    twin: R passed, R goes.
;   punned           what s holds copied out as an i64, by atomicrmw xchg, and
;                    as a ptrtoint passed to a call: l stays, s goes. The i64
;                    copy is the only one of these where s escapes without the
;                    flag; for xchg, cmpxchg and ptrtoint the twin publishes
;                    null in place of what s holds, and l goes in every
;                    configuration.
;   reassemble       s's bytes copied one by one into t, t published by
;                    contents: l stays, t goes.
;   rec / mutual     a recursive callee publishing *p: s goes, l stays; the
;                    mutually recursive twin publishing p itself: s stays.
;   ret_and_contents the callee publishes *p and returns p: s stays; twin
;                    without the return: s goes.
;   indirect         called through a select of two leaves: tokens stays; the
;                    address-taken leaf called directly keeps its own read. Its
;                    twin, the direct call, is @pos in ea-contents-escape.ll.
;   split_blocks     published by contents in one block and by address in the
;                    other: the reader's read stays; twin without the address.
;   self_after       n holds its own address stored after the escape: n stays;
;                    twin: another local's address.
;   out_publish      top-down: the callee stores a fresh object into its
;                    caller's slot, and the caller loads it and publishes it
;                    (EA-P1 with the flag on, found 1 Oct): the object's write
;                    stays. Twins: the caller only writes through it (goes in
;                    every configuration), and the store into the slot itself
;                    (stays without the flag, goes with it: the slot is
;                    published by contents only).

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape=false -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -tsan-ea-verify-journal -tsan-ea-verify-skips -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -tsan-ea-closure-cuts=0 -S | FileCheck %s --check-prefixes=CHECK,ON
; The flow-insensitive variant answers per function: only the negatives hold.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-contents-escape -tsan-ea-flow-insensitive -S | FileCheck %s --check-prefix=CHECK

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.S = type { ptr, i32 }
@g = global ptr null
@gi = global i64 0
@gp = global ptr null
@tbl = global ptr null

declare void @publish(ptr)
declare void @publish_int(i64)
declare { ptr, i64 } @mk()
declare noalias ptr @malloc(i64) nounwind

define internal void @leaf(ptr %slot) sanitize_thread {
  %v = load ptr, ptr %slot, align 8
  call void @publish(ptr %v)
  ret void
}

define internal void @leaf_ro(ptr readonly %slot) sanitize_thread {
  %v = load ptr, ptr %slot, align 8
  call void @publish(ptr %v)
  ret void
}

define internal void @leaf2(ptr %slot) sanitize_thread {
  %v = load ptr, ptr %slot, align 8
  call void @publish(ptr %v)
  ret void
}

; Address taken (stored in @tbl): every caller's argument escapes top-down.
; CHECK-LABEL: define internal void @leaf_t(
; CHECK:       call void @__tsan_read8(ptr %slot)
define internal void @leaf_t(ptr %slot) sanitize_thread {
  %v = load ptr, ptr %slot, align 8
  call void @publish(ptr %v)
  ret void
}

; split_blocks' reader: its caller publishes the object in one block.
; CHECK-LABEL: define internal void @reader(
; CHECK:       call void @__tsan_read4(ptr %p)
define internal void @reader(ptr %p) sanitize_thread {
  %v = load i32, ptr %p, align 4
  ret void
}

; split_twin's reader: published by contents only.
; CHECK-LABEL: define internal void @reader2(
; OFF:         call void @__tsan_read4(ptr %p)
; ON-NOT:      call void @__tsan_read4(ptr %p)
; CHECK:       ret void
define internal void @reader2(ptr %p) sanitize_thread {
  %v = load i32, ptr %p, align 4
  ret void
}

; ---- H1 ----
; CHECK-LABEL: define void @top_contents(
; CHECK:       call void @__tsan_write4(ptr %x)
define void @top_contents(i64 %mask) sanitize_thread {
  %x = alloca i32, align 4
  %tokens = alloca [4 x ptr], align 16
  call void @publish(ptr %x)
  %i = ptrtoint ptr %tokens to i64
  %a = and i64 %i, %mask
  %p = inttoptr i64 %a to ptr
  call void @leaf_ro(ptr %p)
  store i32 1, ptr %x, align 4
  ret void
}

; CHECK-LABEL: define void @top_contents_ev(
; CHECK:       call void @__tsan_write4(ptr %x)
define void @top_contents_ev() sanitize_thread {
  %x = alloca i32, align 4
  call void @publish(ptr %x)
  %agg = call { ptr, i64 } @mk()
  %p = extractvalue { ptr, i64 } %agg, 0
  call void @leaf_ro(ptr %p)
  store i32 1, ptr %x, align 4
  ret void
}

; Twin: the operand resolves to tokens, which goes; x, published, stays.
; CHECK-LABEL: define void @top_contents_twin(
; CHECK:       call void @__tsan_write4(ptr %x)
; OFF:         call void @__tsan_write8(ptr %tokens)
; ON-NOT:      call void @__tsan_write8(ptr %tokens)
; CHECK:       ret void
define void @top_contents_twin() sanitize_thread {
  %x = alloca i32, align 4
  %tokens = alloca [4 x ptr], align 16
  call void @publish(ptr %x)
  call void @leaf_ro(ptr %tokens)
  store i32 1, ptr %x, align 4
  store ptr null, ptr %tokens, align 16
  ret void
}

; ---- H2 (typed struct GEPs, as at -O0) ----
; CHECK-LABEL: define void @field_erased(
; CHECK:       call void @__tsan_write4(ptr %b2)
define void @field_erased() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca %struct.S, align 8
  %a = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 0
  store ptr %l, ptr %a, align 8
  %b = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  store ptr %b, ptr @g, align 8
  %v = load ptr, ptr %a, align 8
  call void @publish(ptr %v)
  %b2 = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  store i32 1, ptr %b2, align 8
  ret void
}

; CHECK-LABEL: define void @field_swallowed(
; CHECK:       call void @__tsan_write4(ptr %b2)
define void @field_swallowed() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca %struct.S, align 8
  %a = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 0
  store ptr %l, ptr %a, align 8
  %v = load ptr, ptr %a, align 8
  call void @publish(ptr %v)
  %b = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  store ptr %b, ptr @g, align 8
  %b2 = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  store i32 1, ptr %b2, align 8
  ret void
}

; CHECK-LABEL: define void @field_two_blocks(
; CHECK:       call void @__tsan_write4(ptr %b2)
define void @field_two_blocks(i1 %c) sanitize_thread {
entry:
  %l = alloca i32, align 4
  %s = alloca %struct.S, align 8
  %a = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 0
  store ptr %l, ptr %a, align 8
  %b = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  br i1 %c, label %pub, label %cont
pub:
  store ptr %b, ptr @g, align 8
  br label %join
cont:
  %v = load ptr, ptr %a, align 8
  call void @publish(ptr %v)
  br label %join
join:
  %b2 = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  store i32 1, ptr %b2, align 8
  ret void
}

; Twin: no field published by address; b2 goes. (s is captured into a local
; slot, or stock's capture rule would drop its checks in both modes.)
; CHECK-LABEL: define void @field_twin(
; OFF:         call void @__tsan_write4(ptr %b2)
; ON-NOT:      call void @__tsan_write4(ptr %b2)
; CHECK:       ret void
define void @field_twin() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca %struct.S, align 8
  %h = alloca ptr, align 8
  store ptr %s, ptr %h, align 8
  %a = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 0
  store ptr %l, ptr %a, align 8
  %v = load ptr, ptr %a, align 8
  call void @publish(ptr %v)
  %b2 = getelementptr inbounds %struct.S, ptr %s, i32 0, i32 1
  store i32 1, ptr %b2, align 8
  ret void
}

; ---- cycle ----
; CHECK-LABEL: define void @cycle(
; CHECK:       call void @__tsan_write4(ptr %O)
define void @cycle() sanitize_thread {
  %O = alloca ptr, align 8
  %P = alloca ptr, align 8
  store ptr %P, ptr %O, align 8
  store ptr %O, ptr %P, align 8
  call void @leaf(ptr %O)
  store i32 1, ptr %O, align 8
  ret void
}

; CHECK-LABEL: define void @cycle_twin(
; OFF:         call void @__tsan_write4(ptr %O)
; ON-NOT:      call void @__tsan_write4(ptr %O)
; CHECK:       ret void
define void @cycle_twin() sanitize_thread {
  %O = alloca ptr, align 8
  %P = alloca ptr, align 8
  %Q = alloca i32, align 4
  store ptr %P, ptr %O, align 8
  store ptr %Q, ptr %P, align 8
  call void @leaf(ptr %O)
  store i32 1, ptr %O, align 8
  ret void
}

; ---- interior ----
; CHECK-LABEL: define void @interior(
; CHECK:       call void @__tsan_write8(ptr %arr)
define void @interior() sanitize_thread {
  %arr = alloca [4 x ptr], align 16
  %e1 = getelementptr i8, ptr %arr, i64 16
  store ptr %e1, ptr %arr, align 16
  call void @leaf(ptr %arr)
  store ptr null, ptr %arr, align 16
  ret void
}

; CHECK-LABEL: define void @interior_twin(
; OFF:         call void @__tsan_write8(ptr %arr)
; ON-NOT:      call void @__tsan_write8(ptr %arr)
; CHECK:       ret void
define void @interior_twin() sanitize_thread {
  %arr = alloca [4 x ptr], align 16
  %other = alloca [4 x ptr], align 16
  %e1 = getelementptr i8, ptr %other, i64 16
  store ptr %e1, ptr %arr, align 16
  call void @leaf(ptr %arr)
  store ptr null, ptr %arr, align 16
  ret void
}

; ---- loaded operand ----
; CHECK-LABEL: define void @loaded_operand(
; CHECK-DAG:   call void @__tsan_write8(ptr %S)
; CHECK-DAG:   call void @__tsan_write4(ptr %l)
; CHECK:       ret void
define void @loaded_operand() sanitize_thread {
  %R = alloca ptr, align 8
  %S = alloca ptr, align 8
  %l = alloca i32, align 4
  store ptr %l, ptr %S, align 8
  store ptr %S, ptr %R, align 8
  %q = load ptr, ptr %R, align 8
  call void @leaf(ptr %q)
  store ptr null, ptr %S, align 8
  store i32 1, ptr %l, align 4
  ret void
}

; Twin: R itself passed; R goes, S and l stay.
; CHECK-LABEL: define void @loaded_operand_twin(
; OFF:         call void @__tsan_write8(ptr %R)
; ON-NOT:      call void @__tsan_write8(ptr %R)
; CHECK:       ret void
define void @loaded_operand_twin() sanitize_thread {
  %R = alloca ptr, align 8
  %S = alloca ptr, align 8
  %l = alloca i32, align 4
  store ptr %l, ptr %S, align 8
  store ptr %S, ptr %R, align 8
  call void @leaf(ptr %R)
  store ptr null, ptr %R, align 8
  ret void
}

; ---- punned: l stays, s goes ----
; CHECK-LABEL: define void @punned(
; CHECK:       call void @__tsan_write4(ptr %l)
; OFF:         call void @__tsan_write8(ptr %s)
; ON-NOT:      call void @__tsan_write8(ptr %s)
; CHECK:       ret void
define void @punned() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %h = alloca ptr, align 8
  store ptr %s, ptr %h, align 8
  store ptr %l, ptr %s, align 8
  %w = load i64, ptr %s, align 8
  store i64 %w, ptr @gi, align 8
  store i32 1, ptr %l, align 4
  store ptr null, ptr %s, align 8
  ret void
}

; CHECK-LABEL: define void @punned_xchg(
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK:       ret void
define void @punned_xchg() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %v = load ptr, ptr %s, align 8
  %old = atomicrmw xchg ptr @gp, ptr %v seq_cst
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @punned_xchg_twin(
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       ret void
define void @punned_xchg_twin() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %v = load ptr, ptr %s, align 8
  %old = atomicrmw xchg ptr @gp, ptr null seq_cst
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @punned_cmpxchg(
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK:       ret void
define void @punned_cmpxchg() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %v = load ptr, ptr %s, align 8
  %r = cmpxchg ptr @gp, ptr null, ptr %v seq_cst seq_cst
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @punned_cmpxchg_twin(
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       ret void
define void @punned_cmpxchg_twin() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %v = load ptr, ptr %s, align 8
  %r = cmpxchg ptr @gp, ptr null, ptr null seq_cst seq_cst
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @punned_int(
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK:       ret void
define void @punned_int() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %v = load ptr, ptr %s, align 8
  %i = ptrtoint ptr %v to i64
  call void @publish_int(i64 %i)
  store i32 1, ptr %l, align 4
  ret void
}

; CHECK-LABEL: define void @punned_int_twin(
; CHECK-NOT:   call void @__tsan_write4(ptr %l)
; CHECK:       ret void
define void @punned_int_twin() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %v = load ptr, ptr %s, align 8
  %i = ptrtoint ptr %v to i64
  call void @publish_int(i64 0)
  store i32 1, ptr %l, align 4
  ret void
}

; ---- bytes reassembled into a local ----
; CHECK-LABEL: define void @reassemble(
; CHECK:       call void @__tsan_write4(ptr %l)
; OFF:         call void @__tsan_write8(ptr %t)
; ON-NOT:      call void @__tsan_write8(ptr %t)
; CHECK:       ret void
define void @reassemble() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  %t = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %b0 = load i8, ptr %s, align 1
  store i8 %b0, ptr %t, align 1
  %s1 = getelementptr i8, ptr %s, i64 1
  %t1 = getelementptr i8, ptr %t, i64 1
  %b1 = load i8, ptr %s1, align 1
  store i8 %b1, ptr %t1, align 1
  call void @leaf(ptr %t)
  store i32 1, ptr %l, align 4
  store ptr null, ptr %t, align 8
  ret void
}

; ---- recursion ----
define internal void @rec(ptr readonly %p, i32 %n) sanitize_thread {
entry:
  %c = icmp sgt i32 %n, 0
  br i1 %c, label %down, label %base
down:
  %m = sub i32 %n, 1
  call void @rec(ptr %p, i32 %m)
  ret void
base:
  %v = load ptr, ptr %p, align 8
  call void @publish(ptr %v)
  ret void
}

define internal void @ra(ptr %p, i32 %n) sanitize_thread {
  call void @rb(ptr %p, i32 %n)
  ret void
}

define internal void @rb(ptr %p, i32 %n) sanitize_thread {
entry:
  %c = icmp sgt i32 %n, 0
  br i1 %c, label %down, label %base
down:
  %m = sub i32 %n, 1
  call void @ra(ptr %p, i32 %m)
  ret void
base:
  call void @publish(ptr %p)
  ret void
}

; CHECK-LABEL: define void @rec_twin(
; CHECK:       call void @__tsan_write4(ptr %l)
; OFF:         call void @__tsan_write8(ptr %s)
; ON-NOT:      call void @__tsan_write8(ptr %s)
; CHECK:       ret void
define void @rec_twin() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @rec(ptr %s, i32 3)
  store i32 1, ptr %l, align 4
  store ptr null, ptr %s, align 8
  ret void
}

; CHECK-LABEL: define void @mutual(
; CHECK:       call void @__tsan_write8(ptr %s)
; CHECK:       ret void
define void @mutual() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @ra(ptr %s, i32 3)
  store ptr null, ptr %s, align 8
  ret void
}

; ---- the callee also returns its argument ----
define internal ptr @f_ret(ptr %p) sanitize_thread {
  %v = load ptr, ptr %p, align 8
  call void @publish(ptr %v)
  ret ptr %p
}

define internal void @f_noret(ptr %p) sanitize_thread {
  %v = load ptr, ptr %p, align 8
  call void @publish(ptr %v)
  ret void
}

; CHECK-LABEL: define void @ret_and_contents(
; CHECK:       call void @__tsan_write8(ptr %s)
; CHECK:       ret void
define void @ret_and_contents() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  %r = call ptr @f_ret(ptr %s)
  store ptr %r, ptr @g, align 8
  store ptr null, ptr %s, align 8
  ret void
}

; CHECK-LABEL: define void @ret_twin(
; OFF:         call void @__tsan_write8(ptr %s)
; ON-NOT:      call void @__tsan_write8(ptr %s)
; CHECK:       ret void
define void @ret_twin() sanitize_thread {
  %l = alloca i32, align 4
  %s = alloca ptr, align 8
  store ptr %l, ptr %s, align 8
  call void @f_noret(ptr %s)
  store ptr null, ptr %s, align 8
  ret void
}

; ---- indirect ----
; CHECK-LABEL: define void @indirect(
; CHECK:       call void @__tsan_write8(ptr %tokens)
; CHECK:       ret void
define void @indirect(i1 %c) sanitize_thread {
  %tokens = alloca [4 x ptr], align 16
  %fp = select i1 %c, ptr @leaf, ptr @leaf2
  call void %fp(ptr %tokens)
  store ptr null, ptr %tokens, align 16
  ret void
}

define void @take_address() sanitize_thread {
  store ptr @leaf_t, ptr @tbl, align 8
  ret void
}

define void @call_leaf_t() sanitize_thread {
  %tokens = alloca [4 x ptr], align 16
  call void @leaf_t(ptr %tokens)
  ret void
}

; ---- split blocks: the readers' checks are at their definitions above ----
define void @split_blocks(i1 %c) sanitize_thread {
entry:
  %s = alloca ptr, align 8
  br i1 %c, label %a, label %b
a:
  call void @leaf(ptr %s)
  br label %j
b:
  call void @publish(ptr %s)
  br label %j
j:
  call void @reader(ptr %s)
  ret void
}

define void @split_twin() sanitize_thread {
  %s = alloca ptr, align 8
  call void @leaf(ptr %s)
  call void @reader2(ptr %s)
  ret void
}

; ---- self_after ----
; CHECK-LABEL: define void @self_after(
; CHECK:       call void @__tsan_write4(ptr %n)
; CHECK:       ret void
define void @self_after() sanitize_thread {
  %n = alloca ptr, align 8
  call void @leaf(ptr %n)
  store ptr %n, ptr %n, align 8
  store i32 1, ptr %n, align 8
  ret void
}

; CHECK-LABEL: define void @self_after_twin(
; OFF:         call void @__tsan_write4(ptr %n)
; ON-NOT:      call void @__tsan_write4(ptr %n)
; CHECK:       ret void
define void @self_after_twin() sanitize_thread {
  %n = alloca ptr, align 8
  %o = alloca i32, align 4
  call void @leaf(ptr %n)
  store ptr %o, ptr %n, align 8
  store i32 1, ptr %n, align 8
  ret void
}

; ---- out_publish: the callee's fresh object, published by the caller ----
; CHECK-LABEL: define internal void @make_out_pub(
; CHECK:       [[T:%[0-9A-Za-z._]+]] = call ptr @malloc(i64 4)
; CHECK:       call void @__tsan_write4(ptr [[T]])
; OFF:         call void @__tsan_write8(ptr %out)
; ON-NOT:      call void @__tsan_write8(ptr %out)
; CHECK:       ret void
define internal void @make_out_pub(ptr nocapture writeonly %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %out, align 8
  ret void
}

; CHECK-LABEL: define internal void @make_out_kept(
; CHECK-NOT:   call void @__tsan_write4(
; CHECK:       ret void
define internal void @make_out_kept(ptr nocapture writeonly %out) noinline sanitize_thread {
  %t = call ptr @malloc(i64 4)
  store i32 42, ptr %t, align 4
  store ptr %t, ptr %out, align 8
  ret void
}

define void @out_publish() sanitize_thread {
  %slot = alloca ptr, align 8
  call void @make_out_pub(ptr %slot)
  %t = load ptr, ptr %slot, align 8
  call void @publish(ptr %t)
  ret void
}

define void @out_kept() sanitize_thread {
  %slot = alloca ptr, align 8
  call void @make_out_kept(ptr %slot)
  %t = load ptr, ptr %slot, align 8
  store i32 7, ptr %t, align 4
  ret void
}
