; -tsan-lo-obj-spec (LO-OBJ-G): an access to an object a spec lock guards
; keeps its check but runs it only when the calling thread does not hold that
; object's own lock (__tsan_lo_obj_held, which reads the lock only from an
; owner inside a live heap block). Types and fields come from the debug
; info; a pointer's type from its debug records or from the member it was
; loaded from.
;
; RUN: rm -rf %t && split-file %s %t
; The shapes below are those of the guarded code alone
; (-tsan-lo-obj-version=false); version.ll shows the plain copies.
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-lo-obj-version=false -S \
; RUN:   | FileCheck %t/embedded.ll
; RUN: opt < %t/pointer.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/param.spec -tsan-lo-obj-version=false -S \
; RUN:   | FileCheck %t/pointer.ll
;
; Plain copies (-tsan-lo-obj-version, the default): a copy with plain checks
; and no tests for calls entered while the thread holds no mutex, picked by
; one test at entry. The IR verifies with the P1-v3 flags as well.
; RUN: opt < %t/version.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/pointer.spec -S | FileCheck %t/version.ll
; A nocopy directive: the function takes the lock itself, so it keeps only
; the guarded copy; the others are copied as before.
; RUN: cat %t/pointer.spec > %t/nocopy.spec && echo 'nocopy v_simple' >> %t/nocopy.spec
; RUN: opt < %t/version.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/nocopy.spec -S | FileCheck %t/version.ll --check-prefix=NOCOPY
; A latch directive (audit A39b, B1): the named function, a reader that takes
; no lock, calls __tsan_lo_obj_latch at entry, in both copies.
; RUN: cat %t/pointer.spec > %t/latch.spec && echo 'latch v_simple' >> %t/latch.spec
; RUN: opt < %t/version.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/latch.spec -S | FileCheck %t/version.ll --check-prefix=LATCH
; A latch that may not run is an error (audit A39c, C1): a module whose
; objects the spec guards must define the function, and no copy of it may
; have been inlined before the pass.
; RUN: cat %t/pointer.spec > %t/latch-missing.spec && echo 'latch nowhere' >> %t/latch-missing.spec
; RUN: not opt < %t/version.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/latch-missing.spec -S 2>&1 | FileCheck %t/version.ll --check-prefix=LATCHMISSING
; RUN: cat %t/pointer.spec > %t/latch-inl.spec && echo 'latch v_callee' >> %t/latch-inl.spec
; RUN: not opt < %t/latchinline.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/latch-inl.spec -S 2>&1 | FileCheck %t/latchinline.ll --check-prefix=LATCHINL
; RUN: opt < %t/version.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/pointer.spec -tsan-lo-obj-version=false -S \
; RUN:   | FileCheck %t/version.ll --check-prefix=NOVER
; RUN: opt < %t/version.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/pointer.spec -tsan-use-dominance-analysis \
; RUN:   -tsan-use-loop-peeling=true -tsan-use-escape-analysis-global \
; RUN:   -tsan-use-lock-ownership -tsan-use-single-threaded -tsan-use-swmr \
; RUN:   -tsan-de-verified -S | FileCheck %t/version.ll --check-prefix=VCOMBO
;
; A spec whose types this unit's debug info does not have elides nothing, and
; so does one with a param directive naming a parameter its function lacks.
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/pointer.spec -tsan-lo-obj-version=false -S \
; RUN:   | FileCheck %t/embedded.ll --check-prefix=UNRESOLVED
; RUN: opt < %t/pointer.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/badparam.spec -S \
; RUN:   | FileCheck %t/pointer.ll --check-prefix=UNRESOLVED
; So does one whose parameter no record binds and whose position the
; signature does not keep: an sret argument before it (with more arguments
; than parameters, and, isolated, with as many), a promoted argument (the
; loaded value at the pointer's position), an aggregate split by the ABI; or
; whose first record binds another argument than its position (audit A25b).
; RUN: opt < %t/pointer.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/shiftparam.spec -S \
; RUN:   | FileCheck %t/pointer.ll --check-prefix=UNRESOLVED
; RUN: sed 's/parse_cell_shifted/sret_only/' %t/shiftparam.spec > %t/sret.spec
; RUN: opt < %t/pointer.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/sret.spec -S \
; RUN:   | FileCheck %t/pointer.ll --check-prefix=UNRESOLVED
; RUN: sed 's/parse_cell_shifted/promoted/' %t/shiftparam.spec > %t/promoted.spec
; RUN: opt < %t/pointer.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/promoted.spec -S \
; RUN:   | FileCheck %t/pointer.ll --check-prefix=UNRESOLVED
; RUN: sed 's/parse_cell_shifted/split/' %t/shiftparam.spec > %t/split.spec
; RUN: opt < %t/pointer.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/split.spec -S \
; RUN:   | FileCheck %t/pointer.ll --check-prefix=UNRESOLVED
; RUN: sed 's/parse_cell_shifted/contra/' %t/shiftparam.spec > %t/contra.spec
; RUN: opt < %t/pointer.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/contra.spec -S \
; RUN:   | FileCheck %t/pointer.ll --check-prefix=UNRESOLVED
;
; Without the flag the module is instrumented as before.
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' -S \
; RUN:   | FileCheck %t/embedded.ll --check-prefix=UNRESOLVED
;
; With the other eliminations and fast paths: the tests stay, the IR verifies.
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-lo-obj-version=false \
; RUN:   -tsan-use-dominance-analysis -tsan-de-verified -S \
; RUN:   | FileCheck %t/embedded.ll --check-prefix=COMBO
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-lo-obj-version=false \
; RUN:   -tsan-inline-hit-test -S | FileCheck %t/embedded.ll --check-prefix=COMBO
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-lo-obj-version=false \
; RUN:   -tsan-use-dominance-analysis -tsan-de-merge -S \
; RUN:   | FileCheck %t/embedded.ll --check-prefix=COMBO
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-lo-obj-version=false \
; RUN:   -tsan-loop-guard -S | FileCheck %t/embedded.ll --check-prefix=COMBO
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-lo-obj-version=false \
; RUN:   -tsan-use-active-thread-count -S \
; RUN:   | FileCheck %t/embedded.ll --check-prefix=COMBO
; The same with plain copies: the guarded copy keeps the shapes, the plain
; copy its checks.
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-use-dominance-analysis \
; RUN:   -tsan-de-verified -S | FileCheck %t/embedded.ll --check-prefixes=COMBO,VCOPY
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-inline-hit-test -S \
; RUN:   | FileCheck %t/embedded.ll --check-prefixes=COMBO,VCOPY
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-use-dominance-analysis \
; RUN:   -tsan-de-merge -S | FileCheck %t/embedded.ll --check-prefixes=COMBO,VCOPY
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-loop-guard -S \
; RUN:   | FileCheck %t/embedded.ll --check-prefixes=COMBO,VCOPY
; RUN: opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/embedded.spec -tsan-use-active-thread-count -S \
; RUN:   | FileCheck %t/embedded.ll --check-prefixes=COMBO,VCOPY
;
; A malformed spec is an error.
; RUN: not opt < %t/embedded.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/bad.spec -disable-output 2>&1 \
; RUN:   | FileCheck %t/embedded.ll --check-prefix=BAD

;--- embedded.spec
# lo_obj.h's shape: the mutex is a member of the owner.
lock Owner mu
root Owner owner self
root Page owner owner

;--- pointer.spec
# SQLite's shape: the owner holds a pointer to its mutex; page bytes hang off
# the page; one owner member is guarded by another lock.
lock BtShared mutex
root BtShared owner self
root MemPage owner pBt
bytes MemPage aData
exclude BtShared nRef

;--- bad.spec
lock Owner mu
root Owner owns self

;--- param.spec
lock BtShared mutex
root BtShared owner self
root MemPage owner pBt
bytes MemPage aData
exclude BtShared nRef
# SQLite's btreeParseCellPtr: the cell text lies in the page's image.
param parse_cell pCell owner pPage
# A function this unit does not define: another unit's directive.
param elsewhere pCell owner pPage
# pPage unused, bound by no record: found by its position.
param parse_cell_nopage pCell owner pPage

;--- shiftparam.spec
lock BtShared mutex
root BtShared owner self
root MemPage owner pBt
param parse_cell_shifted pCell owner pPage

;--- badparam.spec
lock BtShared mutex
root BtShared owner self
root MemPage owner pBt
param parse_cell pNope owner pPage

;--- embedded.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i64 0

declare void @unknown()
declare i64 @strlen(ptr)
declare i32 @setjmp(ptr) returns_twice
declare void @llvm.dbg.value(metadata, metadata, metadata)

; UNRESOLVED-NOT: call i32 @__tsan_lo_obj_held
; BAD: bad.spec:2: cannot read 'root Owner owns self'

; The test's two thread-local inputs, defined by the runtime.
; CHECK: @__tsan_lo_obj_any_held = external thread_local(initialexec) global i32
; CHECK: @__tsan_lo_obj_cached_owner = external thread_local(initialexec) global ptr

; One access to a page: one test (nothing held: not held; the owner, loaded
; from the page, equal to the cached one: held; otherwise the runtime asks,
; the lock embedded at offset 0), the check under it.
; CHECK-LABEL: define i64 @page_read(
; CHECK: [[ANY:%tsan.loobj.any[0-9]*]] = load i32, ptr {{.*}}, !nosanitize
; CHECK: icmp ne i32 [[ANY]], 0
; CHECK: [[OWNER:%tsan.loobj.owner[0-9]*]] = load ptr, ptr {{.*}}, !nosanitize
; CHECK: [[CACHED:%tsan.loobj.cached[0-9]*]] = load ptr, ptr {{.*}}, !nosanitize
; CHECK: icmp eq ptr [[OWNER]], [[CACHED]]
; CHECK: call i32 @__tsan_lo_obj_held(ptr [[OWNER]], i64 0, i32 0)
; CHECK: [[HELD:%tsan.loobj.held[0-9]*]] = phi i1 [ true,
; CHECK: [[ELIDE:%tsan.loobj.elide[0-9]*]] = phi i1 [ false, %{{.*}} ], [ [[HELD]],
; CHECK: xor i1 [[ELIDE]], true
; CHECK: call void @__tsan_read8(
; CHECK: load i64, ptr %d3
; CHECK: ret i64
; COMBO-LABEL: define i64 @page_read(
; COMBO: call i32 @__tsan_lo_obj_held(
; COMBO: [[E:%tsan.loobj.elide[0-9]*]] = phi i1
; COMBO: [[NE:%[0-9]+]] = xor i1 [[E]], true
; COMBO-NEXT: br i1 [[NE]], label %[[CHK:[0-9]+]], label
; COMBO: [[CHK]]:
; COMBO: @__tsan_read8{{(_miss2)?}}(
; VCOPY: .lo.plain:
; VCOPY-NOT: __tsan_lo_obj_held
; VCOPY: @__tsan_read8{{(_miss2)?}}(
; COMBO-LABEL: define i64 @page_two(
define i64 @page_read(ptr %p) sanitize_thread !dbg !40 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !43, metadata !DIExpression()), !dbg !44
  %d3 = getelementptr inbounds i8, ptr %p, i64 32, !dbg !44
  %v = load i64, ptr %d3, align 8, !dbg !44
  ret i64 %v, !dbg !44
}

; A call that may unlock between two accesses: the second is tested again.
; CHECK-LABEL: define i64 @page_two(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read8(
; CHECK: {{call|invoke}} void @unknown()
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @page_two(ptr %p) sanitize_thread !dbg !50 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !51, metadata !DIExpression()), !dbg !52
  %d1 = getelementptr inbounds i8, ptr %p, i64 16, !dbg !52
  %a = load i64, ptr %d1, align 8, !dbg !52
  call void @unknown(), !dbg !52
  %d2 = getelementptr inbounds i8, ptr %p, i64 24, !dbg !52
  %b = load i64, ptr %d2, align 8, !dbg !52
  %s = add i64 %a, %b, !dbg !52
  ret i64 %s, !dbg !52
}

; A call that cannot unlock (strlen): one test serves both accesses.
; CHECK-LABEL: define i64 @page_strlen(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK-NOT: call i32 @__tsan_lo_obj_held(
; CHECK: ret i64
define i64 @page_strlen(ptr %p, ptr %str) sanitize_thread !dbg !55 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !56, metadata !DIExpression()), !dbg !57
  %d1 = getelementptr inbounds i8, ptr %p, i64 16, !dbg !57
  %a = load i64, ptr %d1, align 8, !dbg !57
  %n = call i64 @strlen(ptr %str), !dbg !57
  %d2 = getelementptr inbounds i8, ptr %p, i64 24, !dbg !57
  %b = load i64, ptr %d2, align 8, !dbg !57
  %s = add i64 %a, %n, !dbg !57
  %t = add i64 %s, %b, !dbg !57
  ret i64 %t, !dbg !57
}

; A pointer of no known type keeps its plain check.
; CHECK-LABEL: define i64 @raw_read(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @raw_read(ptr %q) sanitize_thread !dbg !60 {
entry:
  %v = load i64, ptr %q, align 8, !dbg !61
  ret i64 %v, !dbg !61
}

; A phi of a page and an unknown pointer is not a page.
; CHECK-LABEL: define i64 @mixed(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @mixed(ptr %p, ptr %q, i1 %c) sanitize_thread !dbg !65 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !66, metadata !DIExpression()), !dbg !67
  br i1 %c, label %a, label %b, !dbg !67
a:
  br label %join, !dbg !67
b:
  br label %join, !dbg !67
join:
  %r = phi ptr [ %p, %a ], [ %q, %b ]
  %v = load i64, ptr %r, align 8, !dbg !67
  ret i64 %v, !dbg !67
}

; Merged pointers (audit A39). A phi of two pages, each typed by its own
; record, the phi bound to nothing, is a page: one test, its owner read from
; the phi itself (not from an incoming value).
; CHECK-LABEL: define i64 @phi_typed(
; CHECK: [[G:%[^ ]+]] = getelementptr inbounds i8, ptr %r, i64 0
; CHECK: [[OWNER:%tsan.loobj.owner[0-9]*]] = load ptr, ptr [[G]]
; CHECK: call i32 @__tsan_lo_obj_held(ptr [[OWNER]], i64 0, i32 0)
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @phi_typed(ptr %p, ptr %q, i1 %c) sanitize_thread !dbg !300 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !301, metadata !DIExpression()), !dbg !303
  call void @llvm.dbg.value(metadata ptr %q, metadata !302, metadata !DIExpression()), !dbg !303
  br i1 %c, label %a, label %b, !dbg !303
a:
  br label %join, !dbg !303
b:
  br label %join, !dbg !303
join:
  %r = phi ptr [ %p, %a ], [ %q, %b ]
  %d = getelementptr inbounds i8, ptr %r, i64 24, !dbg !303
  %v = load i64, ptr %d, align 8, !dbg !303
  ret i64 %v, !dbg !303
}

; Null carries no object: a page merged with null is a page.
; CHECK-LABEL: define i64 @phi_null(
; CHECK: [[G:%[^ ]+]] = getelementptr inbounds i8, ptr %r, i64 0
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: ret i64
define i64 @phi_null(ptr %p, i1 %c) sanitize_thread !dbg !305 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !306, metadata !DIExpression()), !dbg !307
  br i1 %c, label %a, label %b, !dbg !307
a:
  br label %join, !dbg !307
b:
  br label %join, !dbg !307
join:
  %r = phi ptr [ %p, %a ], [ null, %b ]
  %d = getelementptr inbounds i8, ptr %r, i64 24, !dbg !307
  %v = load i64, ptr %d, align 8, !dbg !307
  ret i64 %v, !dbg !307
}

; A record on the merge itself does not type it when an incoming value is
; unknown: the record speaks for one path (@mixed with a record on %r).
; CHECK-LABEL: define i64 @phi_recorded_mixed(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @phi_recorded_mixed(ptr %p, ptr %q, i1 %c) sanitize_thread !dbg !310 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !311, metadata !DIExpression()), !dbg !313
  br i1 %c, label %a, label %b, !dbg !313
a:
  br label %join, !dbg !313
b:
  br label %join, !dbg !313
join:
  %r = phi ptr [ %p, %a ], [ %q, %b ]
  call void @llvm.dbg.value(metadata ptr %r, metadata !312, metadata !DIExpression()), !dbg !313
  %v = load i64, ptr %r, align 8, !dbg !313
  ret i64 %v, !dbg !313
}

; A loop-carried merge of two pages: the test is inside the loop, so each
; iteration's answer is for that iteration's page.
; CHECK-LABEL: define i64 @phi_loop(
; CHECK: {{^}}loop:
; CHECK: getelementptr inbounds i8, ptr %r, i64 0
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @phi_loop(ptr %p, ptr %q, i64 %n) sanitize_thread !dbg !315 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !316, metadata !DIExpression()), !dbg !318
  call void @llvm.dbg.value(metadata ptr %q, metadata !317, metadata !DIExpression()), !dbg !318
  br label %loop, !dbg !318
loop:
  %r = phi ptr [ %p, %entry ], [ %q, %loop ]
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %s = phi i64 [ 0, %entry ], [ %s1, %loop ]
  %d = getelementptr inbounds i8, ptr %r, i64 24, !dbg !318
  %v = load i64, ptr %d, align 8, !dbg !318
  %s1 = add i64 %s, %v, !dbg !318
  %i1 = add i64 %i, 1, !dbg !318
  %more = icmp ult i64 %i1, %n, !dbg !318
  br i1 %more, label %loop, label %exit, !dbg !318
exit:
  ret i64 %s1, !dbg !318
}

; One value bound to a page and to another struct (a union member read as two
; types, as sqlite3VdbeExec's VdbeCursor.uc): not typed, no test.
; CHECK-LABEL: define i64 @record_other(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @record_other(ptr %p) sanitize_thread !dbg !320 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !321, metadata !DIExpression()), !dbg !323
  call void @llvm.dbg.value(metadata ptr %p, metadata !322, metadata !DIExpression()), !dbg !323
  %d = getelementptr inbounds i8, ptr %p, i64 24, !dbg !323
  %v = load i64, ptr %d, align 8, !dbg !323
  ret i64 %v, !dbg !323
}

; The merge veto (audit A39b): both incoming values are pages, but a record
; binds the merge to another struct, so it is not typed.
; CHECK-LABEL: define i64 @phi_record_other(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @phi_record_other(ptr %p, ptr %q, i1 %c) sanitize_thread !dbg !330 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !331, metadata !DIExpression()), !dbg !334
  call void @llvm.dbg.value(metadata ptr %q, metadata !332, metadata !DIExpression()), !dbg !334
  br i1 %c, label %a, label %b, !dbg !334
a:
  br label %join, !dbg !334
b:
  br label %join, !dbg !334
join:
  %r = phi ptr [ %p, %a ], [ %q, %b ]
  call void @llvm.dbg.value(metadata ptr %r, metadata !333, metadata !DIExpression()), !dbg !334
  %d = getelementptr inbounds i8, ptr %r, i64 24, !dbg !334
  %v = load i64, ptr %d, align 8, !dbg !334
  ret i64 %v, !dbg !334
}

; The veto against the member rule (audit A39b): the value loaded from
; Owner.pages[0] would be a page, but a record binds it to another struct.
; The Owner access keeps its test; the access through the value has none.
; CHECK-LABEL: define i64 @member_record_other(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: load ptr, ptr %slot
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @member_record_other(ptr %o) sanitize_thread !dbg !335 {
entry:
  call void @llvm.dbg.value(metadata ptr %o, metadata !336, metadata !DIExpression()), !dbg !338
  %slot = getelementptr inbounds i8, ptr %o, i64 40, !dbg !338
  %pg = load ptr, ptr %slot, align 8, !dbg !338
  call void @llvm.dbg.value(metadata ptr %pg, metadata !337, metadata !DIExpression()), !dbg !338
  %d = getelementptr inbounds i8, ptr %pg, i64 24, !dbg !338
  %v = load i64, ptr %d, align 8, !dbg !338
  ret i64 %v, !dbg !338
}

; A view as void * or as a pointer to scalars names no other object, so it does
; not veto (the debug-typing premise states this): the page keeps its test.
; CHECK-LABEL: define i64 @record_scalar_views(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @record_scalar_views(ptr %p) sanitize_thread !dbg !340 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !341, metadata !DIExpression()), !dbg !344
  call void @llvm.dbg.value(metadata ptr %p, metadata !342, metadata !DIExpression()), !dbg !344
  call void @llvm.dbg.value(metadata ptr %p, metadata !343, metadata !DIExpression()), !dbg !344
  %d = getelementptr inbounds i8, ptr %p, i64 24, !dbg !344
  %v = load i64, ptr %d, align 8, !dbg !344
  ret i64 %v, !dbg !344
}

; o->pages[i]: an Owner access guarded by o's own lock, and the loaded Page *
; (an array member's element type) a root of its own with its own test.
; CHECK-LABEL: define i64 @owner_pages(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read8(
; CHECK: load ptr, ptr %slot
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read8(
; CHECK: ret i64
define i64 @owner_pages(ptr %o, i64 %i) sanitize_thread !dbg !70 {
entry:
  call void @llvm.dbg.value(metadata ptr %o, metadata !71, metadata !DIExpression()), !dbg !72
  %arr = getelementptr inbounds i8, ptr %o, i64 40, !dbg !72
  %slot = getelementptr inbounds ptr, ptr %arr, i64 %i, !dbg !72
  %pg = load ptr, ptr %slot, align 8, !dbg !72
  %d0 = getelementptr inbounds i8, ptr %pg, i64 8, !dbg !72
  %v = load i64, ptr %d0, align 8, !dbg !72
  ret i64 %v, !dbg !72
}

; Bounds (A24 finding 8): a constant offset past the end of the object, a
; variable index whose stride is not the array's element size, and a pointer
; reached through a phi of offsets are not guarded.
; CHECK-LABEL: define i64 @out_of_bounds(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: ret i64
define i64 @out_of_bounds(ptr %p, ptr %o, i64 %i, i1 %c) sanitize_thread !dbg !85 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !86, metadata !DIExpression()), !dbg !87
  call void @llvm.dbg.value(metadata ptr %o, metadata !88, metadata !DIExpression()), !dbg !87
  %past = getelementptr inbounds i8, ptr %p, i64 80, !dbg !87
  %a = load i64, ptr %past, align 8, !dbg !87
  %arr = getelementptr inbounds i8, ptr %o, i64 40, !dbg !87
  %slot = getelementptr inbounds i32, ptr %arr, i64 %i, !dbg !87
  %b = load i32, ptr %slot, align 4, !dbg !87
  %b64 = zext i32 %b to i64, !dbg !87
  %d1 = getelementptr inbounds i8, ptr %p, i64 16, !dbg !87
  %d2 = getelementptr inbounds i8, ptr %p, i64 24, !dbg !87
  %q = select i1 %c, ptr %d1, ptr %d2, !dbg !87
  %v = load i64, ptr %q, align 8, !dbg !87
  %s1 = add i64 %a, %b64, !dbg !87
  %s = add i64 %s1, %v, !dbg !87
  ret i64 %s, !dbg !87
}

; An access to a global: a constant carries no debug records of its own, so
; it has no root type (asking for them asserted on SQLite).
; CHECK-LABEL: define i64 @global_read(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read8(ptr @g)
; CHECK: ret i64
define i64 @global_read() sanitize_thread !dbg !80 {
entry:
  %v = load i64, ptr @g, align 8, !dbg !81
  ret i64 %v, !dbg !81
}

; A function that calls setjmp gets no test: a second return would reach the
; accesses with an old answer.
; CHECK-LABEL: define i64 @with_setjmp(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: ret i64
define i64 @with_setjmp(ptr %p, ptr %env) sanitize_thread !dbg !75 {
entry:
  call void @llvm.dbg.value(metadata ptr %p, metadata !76, metadata !DIExpression()), !dbg !77
  %r = call i32 @setjmp(ptr %env), !dbg !77
  %d3 = getelementptr inbounds i8, ptr %p, i64 32, !dbg !77
  %v = load i64, ptr %d3, align 8, !dbg !77
  ret i64 %v, !dbg !77
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!1, !2}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "hand-written", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !4)
!1 = !{i32 7, !"Dwarf Version", i32 5}
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DIFile(filename: "lo_obj.c", directory: "/t")
!4 = !{!11, !23}
!10 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
; struct Owner { pthread_mutex_t mu (40 bytes, stood in by long[5]); Page *pages[4]; }
!11 = !DICompositeType(tag: DW_TAG_structure_type, name: "Owner", file: !3, size: 576, elements: !12)
!12 = !{!13, !14}
!13 = !DIDerivedType(tag: DW_TAG_member, name: "mu", scope: !11, file: !3, baseType: !15, size: 320)
!14 = !DIDerivedType(tag: DW_TAG_member, name: "pages", scope: !11, file: !3, baseType: !18, size: 256, offset: 320)
!15 = !DICompositeType(tag: DW_TAG_array_type, baseType: !10, size: 320, elements: !16)
!16 = !{!17}
!17 = !DISubrange(count: 5)
!18 = !DICompositeType(tag: DW_TAG_array_type, baseType: !19, size: 256, elements: !20)
!19 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !22, size: 64)
!20 = !{!21}
!21 = !DISubrange(count: 4)
; typedef struct Page { Owner *owner; long data[8]; } Page;
!22 = !DIDerivedType(tag: DW_TAG_typedef, name: "Page", file: !3, baseType: !23)
!23 = !DICompositeType(tag: DW_TAG_structure_type, name: "Page", file: !3, size: 576, elements: !24)
!24 = !{!25, !26}
!25 = !DIDerivedType(tag: DW_TAG_member, name: "owner", scope: !23, file: !3, baseType: !27, size: 64)
!26 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !23, file: !3, baseType: !28, size: 512, offset: 64)
!27 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !11, size: 64)
!28 = !DICompositeType(tag: DW_TAG_array_type, baseType: !10, size: 512, elements: !29)
!29 = !{!30}
!30 = !DISubrange(count: 8)
!31 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!32 = !DISubroutineType(types: !33)
!33 = !{!10, !19}
!34 = !DISubroutineType(types: !35)
!35 = !{!10, !27, !10}

!40 = distinct !DISubprogram(name: "page_read", scope: !3, file: !3, line: 10, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!43 = !DILocalVariable(name: "p", arg: 1, scope: !40, file: !3, line: 10, type: !19)
!44 = !DILocation(line: 11, scope: !40)
!50 = distinct !DISubprogram(name: "page_two", scope: !3, file: !3, line: 20, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!51 = !DILocalVariable(name: "p", arg: 1, scope: !50, file: !3, line: 20, type: !19)
!52 = !DILocation(line: 21, scope: !50)
!55 = distinct !DISubprogram(name: "page_strlen", scope: !3, file: !3, line: 30, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!56 = !DILocalVariable(name: "p", arg: 1, scope: !55, file: !3, line: 30, type: !19)
!57 = !DILocation(line: 31, scope: !55)
!60 = distinct !DISubprogram(name: "raw_read", scope: !3, file: !3, line: 40, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!61 = !DILocation(line: 41, scope: !60)
!65 = distinct !DISubprogram(name: "mixed", scope: !3, file: !3, line: 50, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!66 = !DILocalVariable(name: "p", arg: 1, scope: !65, file: !3, line: 50, type: !19)
!67 = !DILocation(line: 51, scope: !65)
!70 = distinct !DISubprogram(name: "owner_pages", scope: !3, file: !3, line: 60, type: !34, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!71 = !DILocalVariable(name: "o", arg: 1, scope: !70, file: !3, line: 60, type: !27)
!72 = !DILocation(line: 61, scope: !70)
!75 = distinct !DISubprogram(name: "with_setjmp", scope: !3, file: !3, line: 70, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!76 = !DILocalVariable(name: "p", arg: 1, scope: !75, file: !3, line: 70, type: !19)
!77 = !DILocation(line: 71, scope: !75)
!80 = distinct !DISubprogram(name: "global_read", scope: !3, file: !3, line: 80, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!81 = !DILocation(line: 81, scope: !80)
!85 = distinct !DISubprogram(name: "out_of_bounds", scope: !3, file: !3, line: 85, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!86 = !DILocalVariable(name: "p", arg: 1, scope: !85, file: !3, line: 85, type: !19)
!87 = !DILocation(line: 86, scope: !85)
!88 = !DILocalVariable(name: "o", arg: 2, scope: !85, file: !3, line: 85, type: !27)

!300 = distinct !DISubprogram(name: "phi_typed", scope: !3, file: !3, line: 100, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!301 = !DILocalVariable(name: "p", arg: 1, scope: !300, file: !3, line: 100, type: !19)
!302 = !DILocalVariable(name: "q", arg: 2, scope: !300, file: !3, line: 100, type: !19)
!303 = !DILocation(line: 101, scope: !300)
!305 = distinct !DISubprogram(name: "phi_null", scope: !3, file: !3, line: 105, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!306 = !DILocalVariable(name: "p", arg: 1, scope: !305, file: !3, line: 105, type: !19)
!307 = !DILocation(line: 106, scope: !305)
!310 = distinct !DISubprogram(name: "phi_recorded_mixed", scope: !3, file: !3, line: 110, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!311 = !DILocalVariable(name: "p", arg: 1, scope: !310, file: !3, line: 110, type: !19)
!312 = !DILocalVariable(name: "r", scope: !310, file: !3, line: 111, type: !19)
!313 = !DILocation(line: 111, scope: !310)
!315 = distinct !DISubprogram(name: "phi_loop", scope: !3, file: !3, line: 115, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!316 = !DILocalVariable(name: "p", arg: 1, scope: !315, file: !3, line: 115, type: !19)
!317 = !DILocalVariable(name: "q", arg: 2, scope: !315, file: !3, line: 115, type: !19)
!318 = !DILocation(line: 116, scope: !315)
!320 = distinct !DISubprogram(name: "record_other", scope: !3, file: !3, line: 120, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!321 = !DILocalVariable(name: "p", arg: 1, scope: !320, file: !3, line: 120, type: !19)
!322 = !DILocalVariable(name: "o", scope: !320, file: !3, line: 121, type: !325)
!323 = !DILocation(line: 121, scope: !320)
; struct Other { long a[9]; }: not a root.
!324 = !DICompositeType(tag: DW_TAG_structure_type, name: "Other", file: !3, size: 576, elements: !{})
!325 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !324, size: 64)
!330 = distinct !DISubprogram(name: "phi_record_other", scope: !3, file: !3, line: 125, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!331 = !DILocalVariable(name: "p", arg: 1, scope: !330, file: !3, line: 125, type: !19)
!332 = !DILocalVariable(name: "q", arg: 2, scope: !330, file: !3, line: 125, type: !19)
!333 = !DILocalVariable(name: "r", scope: !330, file: !3, line: 126, type: !325)
!334 = !DILocation(line: 126, scope: !330)
!335 = distinct !DISubprogram(name: "member_record_other", scope: !3, file: !3, line: 130, type: !34, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!336 = !DILocalVariable(name: "o", arg: 1, scope: !335, file: !3, line: 130, type: !27)
!337 = !DILocalVariable(name: "x", scope: !335, file: !3, line: 131, type: !325)
!338 = !DILocation(line: 131, scope: !335)
!340 = distinct !DISubprogram(name: "record_scalar_views", scope: !3, file: !3, line: 135, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!341 = !DILocalVariable(name: "p", arg: 1, scope: !340, file: !3, line: 135, type: !19)
!342 = !DILocalVariable(name: "v", scope: !340, file: !3, line: 136, type: !31)
!343 = !DILocalVariable(name: "w", scope: !340, file: !3, line: 136, type: !345)
!344 = !DILocation(line: 136, scope: !340)
!345 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !10, size: 64)

;--- pointer.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @llvm.dbg.value(metadata, metadata, metadata)

; UNRESOLVED-NOT: call i32 @__tsan_lo_obj_held

; pPage->aData, then a byte of the page: both guarded by pPage->pBt->mutex
; (a pointer at offset 8 of the owner), one test.
; CHECK-LABEL: define i8 @page_byte(
; CHECK: [[OWNER:%tsan.loobj.owner[0-9]*]] = load ptr, ptr {{.*}}, !nosanitize
; CHECK: call i32 @__tsan_lo_obj_held(ptr [[OWNER]], i64 8, i32 1)
; CHECK-NOT: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read8(
; CHECK: load ptr, ptr %aDataP
; CHECK: call void @__tsan_read1(
; CHECK: load i8, ptr %byte
; CHECK: ret i8
define i8 @page_byte(ptr %pPage, i64 %i) sanitize_thread !dbg !40 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !43, metadata !DIExpression()), !dbg !44
  %aDataP = getelementptr inbounds i8, ptr %pPage, i64 8, !dbg !44
  %aData = load ptr, ptr %aDataP, align 8, !dbg !44
  %byte = getelementptr inbounds i8, ptr %aData, i64 %i, !dbg !44
  %v = load i8, ptr %byte, align 1, !dbg !44
  ret i8 %v, !dbg !44
}

; BtShared owns itself; nRef is excluded and keeps a plain check.
; CHECK-LABEL: define i32 @bt_fields(
; CHECK: call i32 @__tsan_lo_obj_held(ptr %pBt, i64 8, i32 1)
; CHECK: [[E:%tsan.loobj.elide[0-9]*]] = phi i1
; CHECK: xor i1 [[E]], true
; CHECK: call void @__tsan_read4(
; CHECK: load i32, ptr %x
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read4(ptr %nRef)
; CHECK-NEXT: load i32, ptr %nRef
; CHECK: ret i32
define i32 @bt_fields(ptr %pBt) sanitize_thread !dbg !50 {
entry:
  call void @llvm.dbg.value(metadata ptr %pBt, metadata !51, metadata !DIExpression()), !dbg !52
  %x = getelementptr inbounds i8, ptr %pBt, i64 20, !dbg !52
  %a = load i32, ptr %x, align 4, !dbg !52
  %nRef = getelementptr inbounds i8, ptr %pBt, i64 16, !dbg !52
  %b = load i32, ptr %nRef, align 4, !dbg !52
  %s = add i32 %a, %b, !dbg !52
  ret i32 %s, !dbg !52
}

declare i32 @pthread_mutex_unlock(ptr)

; A variable byte index into a BtShared (which has an excluded member) is not
; guarded: it cannot be bounded to a member.
; CHECK-LABEL: define i32 @exclude_var(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: ret i32
define i32 @exclude_var(ptr %pBt, i64 %i) sanitize_thread !dbg !75 {
entry:
  call void @llvm.dbg.value(metadata ptr %pBt, metadata !76, metadata !DIExpression()), !dbg !77
  %f = getelementptr inbounds i8, ptr %pBt, i64 %i, !dbg !77
  %a = load i32, ptr %f, align 4, !dbg !77
  ret i32 %a, !dbg !77
}

; A store to the lock field keeps its plain check and clears the thread's
; cached owner right after it (A24b, N1).
; CHECK-LABEL: define void @lock_store(
; CHECK: call void @__tsan_write8(
; CHECK-NEXT: store ptr %m, ptr %mu
; CHECK-NEXT: [[C:%[0-9]+]] = call ptr @llvm.threadlocal.address.p0(ptr @__tsan_lo_obj_cached_owner)
; CHECK-NEXT: store ptr null, ptr [[C]]
; CHECK: ret void
define void @lock_store(ptr %pBt, ptr %m) sanitize_thread !dbg !80 {
entry:
  call void @llvm.dbg.value(metadata ptr %pBt, metadata !81, metadata !DIExpression()), !dbg !82
  %mu = getelementptr inbounds i8, ptr %pBt, i64 8, !dbg !82
  store ptr %m, ptr %mu, align 8, !dbg !82
  ret void, !dbg !82
}

; A declared unlock between two accesses: the second is tested again.
; CHECK-LABEL: define i32 @unlock_between(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: {{call|invoke}} i32 @pthread_mutex_unlock(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: ret i32
define i32 @unlock_between(ptr %pPage, ptr %m) sanitize_thread !dbg !60 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !61, metadata !DIExpression()), !dbg !62
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !62
  %a = load i32, ptr %nc, align 4, !dbg !62
  %u = call i32 @pthread_mutex_unlock(ptr %m), !dbg !62
  %b = load i32, ptr %nc, align 4, !dbg !62
  %s = add i32 %a, %b, !dbg !62
  ret i32 %s, !dbg !62
}

; A release in the loop's latch: the access in the loop cannot reuse the test
; in front of the loop, and gets its own.
; CHECK-LABEL: define i32 @latch_release(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: loop:
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: ret i32
define i32 @latch_release(ptr %pPage, ptr %m, i32 %n) sanitize_thread !dbg !65 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !66, metadata !DIExpression()), !dbg !67
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !67
  %a = load i32, ptr %nc, align 4, !dbg !67
  br label %loop, !dbg !67
loop:
  %i = phi i32 [ 0, %entry ], [ %i1, %loop ]
  %b = load i32, ptr %nc, align 4, !dbg !67
  %u = call i32 @pthread_mutex_unlock(ptr %m), !dbg !67
  %i1 = add i32 %i, 1, !dbg !67
  %c = icmp slt i32 %i1, %n, !dbg !67
  br i1 %c, label %loop, label %exit, !dbg !67
exit:
  ret i32 %a, !dbg !67
}

; A store to the owner field keeps its plain check, and ends reuse: the
; access after it is tested again.
; CHECK-LABEL: define i32 @owner_store(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: load i32, ptr %nc
; CHECK: call void @__tsan_write8(ptr %pPage)
; CHECK-NEXT: store ptr %bt, ptr %pPage
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: ret i32
define i32 @owner_store(ptr %pPage, ptr %bt) sanitize_thread !dbg !70 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !71, metadata !DIExpression()), !dbg !72
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !72
  %a = load i32, ptr %nc, align 4, !dbg !72
  store ptr %bt, ptr %pPage, align 8, !dbg !72
  %b = load i32, ptr %nc, align 4, !dbg !72
  %s = add i32 %a, %b, !dbg !72
  ret i32 %s, !dbg !72
}

; Merged pointers (audit A39, finding 2). A store to the owner field through
; a select of two typed pages keeps its check and ends reuse: the access after
; it is tested again.
; CHECK-LABEL: define i32 @phi_owner_store(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: load i32, ptr %nc
; CHECK: call void @__tsan_write8(ptr %pPage)
; CHECK-NEXT: store ptr %bt, ptr %pPage
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: ret i32
define i32 @phi_owner_store(ptr %p1, ptr %p2, i1 %c, ptr %bt) sanitize_thread !dbg !300 {
entry:
  call void @llvm.dbg.value(metadata ptr %p1, metadata !301, metadata !DIExpression()), !dbg !303
  call void @llvm.dbg.value(metadata ptr %p2, metadata !302, metadata !DIExpression()), !dbg !303
  %pPage = select i1 %c, ptr %p1, ptr %p2, !dbg !303
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !303
  %a = load i32, ptr %nc, align 4, !dbg !303
  store ptr %bt, ptr %pPage, align 8, !dbg !303
  %b = load i32, ptr %nc, align 4, !dbg !303
  %s = add i32 %a, %b, !dbg !303
  ret i32 %s, !dbg !303
}

; A store through the same select to another field (aData) is not an owner
; write: its range is exact, so reuse goes on and one test serves all three.
; CHECK-LABEL: define i32 @phi_field_store(
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK-NOT: call i32 @__tsan_lo_obj_held(
; CHECK: ret i32
define i32 @phi_field_store(ptr %p1, ptr %p2, i1 %c, ptr %d) sanitize_thread !dbg !305 {
entry:
  call void @llvm.dbg.value(metadata ptr %p1, metadata !306, metadata !DIExpression()), !dbg !308
  call void @llvm.dbg.value(metadata ptr %p2, metadata !307, metadata !DIExpression()), !dbg !308
  %pPage = select i1 %c, ptr %p1, ptr %p2, !dbg !308
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !308
  %a = load i32, ptr %nc, align 4, !dbg !308
  %aDataP = getelementptr inbounds i8, ptr %pPage, i64 8, !dbg !308
  store ptr %d, ptr %aDataP, align 8, !dbg !308
  %b = load i32, ptr %nc, align 4, !dbg !308
  %s = add i32 %a, %b, !dbg !308
  ret i32 %s, !dbg !308
}

; An excluded member through a typed merge keeps its plain check.
; CHECK-LABEL: define i32 @phi_excluded(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read4(
; CHECK: ret i32
define i32 @phi_excluded(ptr %b1, ptr %b2, i1 %c) sanitize_thread !dbg !310 {
entry:
  call void @llvm.dbg.value(metadata ptr %b1, metadata !311, metadata !DIExpression()), !dbg !313
  call void @llvm.dbg.value(metadata ptr %b2, metadata !312, metadata !DIExpression()), !dbg !313
  %pBt = select i1 %c, ptr %b1, ptr %b2, !dbg !313
  %nRef = getelementptr inbounds i8, ptr %pBt, i64 16, !dbg !313
  %v = load i32, ptr %nRef, align 4, !dbg !313
  ret i32 %v, !dbg !313
}

; A param directive: the bytes pCell points to are guarded by pPage's owner
; (pPage->pBt, whose mutex pointer is at offset 8).
; CHECK-LABEL: define i8 @parse_cell(
; CHECK: [[OWNER:%tsan.loobj.owner[0-9]*]] = load ptr, ptr {{.*}}, !nosanitize
; CHECK: call i32 @__tsan_lo_obj_held(ptr [[OWNER]], i64 8, i32 1)
; CHECK: call void @__tsan_read1(ptr %p1)
; CHECK: ret i8
define i8 @parse_cell(ptr %pPage, ptr %pCell) sanitize_thread !dbg !100 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !101, metadata !DIExpression()), !dbg !103
  call void @llvm.dbg.value(metadata ptr %pCell, metadata !102, metadata !DIExpression()), !dbg !103
  %p1 = getelementptr inbounds i8, ptr %pCell, i64 1, !dbg !103
  %v = load i8, ptr %p1, align 1, !dbg !103
  ret i8 %v, !dbg !103
}

; The same parameters in a function the spec does not name: plain checks.
; CHECK-LABEL: define i8 @other_cell(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: ret i8
define i8 @other_cell(ptr %pPage, ptr %pCell) sanitize_thread !dbg !105 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !106, metadata !DIExpression()), !dbg !108
  call void @llvm.dbg.value(metadata ptr %pCell, metadata !107, metadata !DIExpression()), !dbg !108
  %p1 = getelementptr inbounds i8, ptr %pCell, i64 1, !dbg !108
  %v = load i8, ptr %p1, align 1, !dbg !108
  ret i8 %v, !dbg !108
}

; A parameter the body never reads, which no debug record binds (SQLite's
; btreeParseCellPtrNoPayload): found by its position, which the signature
; keeps. The test reads through it, so it loses readnone.
; CHECK-LABEL: define i8 @parse_cell_nopage(ptr %pPage, ptr %pCell)
; CHECK: call i32 @__tsan_lo_obj_held(ptr {{.*}}, i64 8, i32 1)
; CHECK: call void @__tsan_read1(ptr %p1)
; CHECK: ret i8
define i8 @parse_cell_nopage(ptr readnone %pPage, ptr %pCell) sanitize_thread !dbg !120 {
entry:
  call void @llvm.dbg.value(metadata ptr %pCell, metadata !122, metadata !DIExpression()), !dbg !123
  %p1 = getelementptr inbounds i8, ptr %pCell, i64 1, !dbg !123
  %v = load i8, ptr %p1, align 1, !dbg !123
  ret i8 %v, !dbg !123
}

; The same with an sret argument first: the source positions are not the IR
; ones (the shiftparam spec names it and leaves the unit unresolved).
define void @parse_cell_shifted(ptr sret(i8) %ret, ptr %pPage, ptr %pCell) sanitize_thread !dbg !125 {
entry:
  call void @llvm.dbg.value(metadata ptr %pCell, metadata !127, metadata !DIExpression()), !dbg !128
  %p1 = getelementptr inbounds i8, ptr %pCell, i64 1, !dbg !128
  %v = load i8, ptr %p1, align 1, !dbg !128
  store i8 %v, ptr %ret, align 1, !dbg !128
  ret void, !dbg !128
}

; A call of it: the root parameter loses readnone at the call too, and the
; call's memory effects now include reads (audit A25b, finding 2).
; CHECK-LABEL: define i8 @call_nopage(
; CHECK: {{call|invoke}} i8 @parse_cell_nopage(ptr %p, ptr %c) #[[CA:[0-9]+]]
define i8 @call_nopage(ptr %p, ptr %c) sanitize_thread {
entry:
  %v = call i8 @parse_cell_nopage(ptr readnone %p, ptr %c) memory(argmem: read)
  ret i8 %v
}

; The sret test above, isolated: as many arguments as parameters.
define void @sret_only(ptr sret(i8) %ret, ptr %pPage, ptr %pCell) sanitize_thread !dbg !170 {
entry:
  call void @llvm.dbg.value(metadata ptr %pCell, metadata !173, metadata !DIExpression()), !dbg !174
  %v = load i8, ptr %pCell, align 1, !dbg !174
  store i8 %v, ptr %ret, align 1, !dbg !174
  ret void, !dbg !174
}

; ArgumentPromotion (-O3) left the value loaded from u8 **pCell at pCell's
; position, and an undef record: the position binds an argument with uses.
define internal i8 @promoted(ptr %pPage, ptr %pCell.0.val) sanitize_thread !dbg !140 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !141, metadata !DIExpression()), !dbg !143
  call void @llvm.dbg.value(metadata ptr undef, metadata !142, metadata !DIExpression()), !dbg !143
  %v = load i8, ptr %pCell.0.val, align 1, !dbg !143
  ret i8 %v, !dbg !143
}

; void split(struct Pair p, MemPage *pPage, struct Empty e, u8 *pCell): the
; ABI splits p in two and drops e, the count stays, the positions shift.
define void @split(ptr %p.coerce0, ptr %p.coerce1, ptr %pPage, ptr %pCell) sanitize_thread !dbg !150 {
entry:
  call void @llvm.dbg.value(metadata ptr poison, metadata !151, metadata !DIExpression()), !dbg !153
  call void @llvm.dbg.value(metadata ptr %pCell, metadata !152, metadata !DIExpression()), !dbg !153
  %v = load i8, ptr %pCell, align 1, !dbg !153
  store i8 %v, ptr %pCell, align 1, !dbg !153
  ret void, !dbg !153
}

; pPage's first record binds %pCell, not its position.
define i8 @contra(ptr %pPage, ptr %pCell) sanitize_thread !dbg !160 {
entry:
  call void @llvm.dbg.value(metadata ptr %pCell, metadata !161, metadata !DIExpression()), !dbg !163
  call void @llvm.dbg.value(metadata ptr %pCell, metadata !162, metadata !DIExpression()), !dbg !163
  %v = load i8, ptr %pCell, align 1, !dbg !163
  ret i8 %v, !dbg !163
}

; A struct named like a root but declared inside a function is another type
; (audit A24, finding 7): no test.
; CHECK-LABEL: define i32 @local_type(
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: ret i32
; CHECK: attributes #[[CA]] = { memory(read) }
define i32 @local_type(ptr %q) sanitize_thread !dbg !110 {
entry:
  call void @llvm.dbg.value(metadata ptr %q, metadata !111, metadata !DIExpression()), !dbg !112
  %nc = getelementptr inbounds i8, ptr %q, i64 16, !dbg !112
  %a = load i32, ptr %nc, align 4, !dbg !112
  ret i32 %a, !dbg !112
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!1, !2}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "hand-written", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !4)
!1 = !{i32 7, !"Dwarf Version", i32 5}
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DIFile(filename: "btree.c", directory: "/t")
!4 = !{!11, !23}
!10 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!9 = !DIBasicType(name: "unsigned char", size: 8, encoding: DW_ATE_unsigned_char)
; struct BtShared { void *pad; sqlite3_mutex *mutex; int nRef; int x; }
!11 = !DICompositeType(tag: DW_TAG_structure_type, name: "BtShared", file: !3, size: 192, elements: !12)
!12 = !{!13, !14, !15, !16}
!13 = !DIDerivedType(tag: DW_TAG_member, name: "pad", scope: !11, file: !3, baseType: !17, size: 64)
!14 = !DIDerivedType(tag: DW_TAG_member, name: "mutex", scope: !11, file: !3, baseType: !17, size: 64, offset: 64)
!15 = !DIDerivedType(tag: DW_TAG_member, name: "nRef", scope: !11, file: !3, baseType: !10, size: 32, offset: 128)
!16 = !DIDerivedType(tag: DW_TAG_member, name: "x", scope: !11, file: !3, baseType: !10, size: 32, offset: 160)
!17 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
; struct MemPage { BtShared *pBt; u8 *aData; int nCell; }
!23 = !DICompositeType(tag: DW_TAG_structure_type, name: "MemPage", file: !3, size: 192, elements: !24)
!24 = !{!25, !26, !27}
!25 = !DIDerivedType(tag: DW_TAG_member, name: "pBt", scope: !23, file: !3, baseType: !28, size: 64)
!26 = !DIDerivedType(tag: DW_TAG_member, name: "aData", scope: !23, file: !3, baseType: !29, size: 64, offset: 64)
!27 = !DIDerivedType(tag: DW_TAG_member, name: "nCell", scope: !23, file: !3, baseType: !10, size: 32, offset: 128)
!28 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !11, size: 64)
!29 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !9, size: 64)
!30 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !23, size: 64)
!32 = !DISubroutineType(types: !33)
!33 = !{!10, !30}

!40 = distinct !DISubprogram(name: "page_byte", scope: !3, file: !3, line: 10, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!43 = !DILocalVariable(name: "pPage", arg: 1, scope: !40, file: !3, line: 10, type: !30)
!44 = !DILocation(line: 11, scope: !40)
!50 = distinct !DISubprogram(name: "bt_fields", scope: !3, file: !3, line: 20, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!51 = !DILocalVariable(name: "pBt", arg: 1, scope: !50, file: !3, line: 20, type: !28)
!52 = !DILocation(line: 21, scope: !50)
!60 = distinct !DISubprogram(name: "unlock_between", scope: !3, file: !3, line: 30, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!61 = !DILocalVariable(name: "pPage", arg: 1, scope: !60, file: !3, line: 30, type: !30)
!62 = !DILocation(line: 31, scope: !60)
!65 = distinct !DISubprogram(name: "latch_release", scope: !3, file: !3, line: 40, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!66 = !DILocalVariable(name: "pPage", arg: 1, scope: !65, file: !3, line: 40, type: !30)
!67 = !DILocation(line: 41, scope: !65)
!70 = distinct !DISubprogram(name: "owner_store", scope: !3, file: !3, line: 50, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!71 = !DILocalVariable(name: "pPage", arg: 1, scope: !70, file: !3, line: 50, type: !30)
!72 = !DILocation(line: 51, scope: !70)
!75 = distinct !DISubprogram(name: "exclude_var", scope: !3, file: !3, line: 60, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!76 = !DILocalVariable(name: "pBt", arg: 1, scope: !75, file: !3, line: 60, type: !28)
!77 = !DILocation(line: 61, scope: !75)
!80 = distinct !DISubprogram(name: "lock_store", scope: !3, file: !3, line: 70, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!81 = !DILocalVariable(name: "pBt", arg: 1, scope: !80, file: !3, line: 70, type: !28)
!82 = !DILocation(line: 71, scope: !80)
!100 = distinct !DISubprogram(name: "parse_cell", scope: !3, file: !3, line: 60, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!101 = !DILocalVariable(name: "pPage", arg: 1, scope: !100, file: !3, line: 60, type: !30)
!102 = !DILocalVariable(name: "pCell", arg: 2, scope: !100, file: !3, line: 60, type: !29)
!103 = !DILocation(line: 61, scope: !100)
!105 = distinct !DISubprogram(name: "other_cell", scope: !3, file: !3, line: 70, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!106 = !DILocalVariable(name: "pPage", arg: 1, scope: !105, file: !3, line: 70, type: !30)
!107 = !DILocalVariable(name: "pCell", arg: 2, scope: !105, file: !3, line: 70, type: !29)
!108 = !DILocation(line: 71, scope: !105)
!110 = distinct !DISubprogram(name: "local_type", scope: !3, file: !3, line: 80, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
; struct MemPage declared inside local_type, with the file-scope one's layout.
!113 = !DICompositeType(tag: DW_TAG_structure_type, name: "MemPage", scope: !110, file: !3, size: 192, elements: !114)
!114 = !{!115, !116, !117}
!115 = !DIDerivedType(tag: DW_TAG_member, name: "pBt", scope: !113, file: !3, baseType: !28, size: 64)
!116 = !DIDerivedType(tag: DW_TAG_member, name: "aData", scope: !113, file: !3, baseType: !29, size: 64, offset: 64)
!117 = !DIDerivedType(tag: DW_TAG_member, name: "nCell", scope: !113, file: !3, baseType: !10, size: 32, offset: 128)
!118 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !113, size: 64)
!111 = !DILocalVariable(name: "q", arg: 1, scope: !110, file: !3, line: 80, type: !118)
!112 = !DILocation(line: 81, scope: !110)
!120 = distinct !DISubprogram(name: "parse_cell_nopage", scope: !3, file: !3, line: 90, type: !129, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !130)
!121 = !DILocalVariable(name: "pPage", arg: 1, scope: !120, file: !3, line: 90, type: !30)
!122 = !DILocalVariable(name: "pCell", arg: 2, scope: !120, file: !3, line: 90, type: !29)
!123 = !DILocation(line: 91, scope: !120)
!125 = distinct !DISubprogram(name: "parse_cell_shifted", scope: !3, file: !3, line: 95, type: !129, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !131)
!126 = !DILocalVariable(name: "pPage", arg: 1, scope: !125, file: !3, line: 95, type: !30)
!127 = !DILocalVariable(name: "pCell", arg: 2, scope: !125, file: !3, line: 95, type: !29)
!128 = !DILocation(line: 96, scope: !125)
; void (MemPage *, u8 *)
!129 = !DISubroutineType(types: !{null, !30, !29})
!130 = !{!121, !122}
!131 = !{!126, !127}
; u8 promoted(MemPage *, u8 **)
!140 = distinct !DISubprogram(name: "promoted", scope: !3, file: !3, line: 100, type: !145, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!141 = !DILocalVariable(name: "pPage", arg: 1, scope: !140, file: !3, line: 100, type: !30)
!142 = !DILocalVariable(name: "pCell", arg: 2, scope: !140, file: !3, line: 100, type: !144)
!143 = !DILocation(line: 101, scope: !140)
!144 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !29, size: 64)
!145 = !DISubroutineType(types: !{!9, !30, !144})
; void split(struct Pair, MemPage *, struct Empty, u8 *)
!150 = distinct !DISubprogram(name: "split", scope: !3, file: !3, line: 110, type: !154, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !157)
!151 = !DILocalVariable(name: "pPage", arg: 2, scope: !150, file: !3, line: 110, type: !30)
!152 = !DILocalVariable(name: "pCell", arg: 4, scope: !150, file: !3, line: 110, type: !29)
!153 = !DILocation(line: 111, scope: !150)
!154 = !DISubroutineType(types: !{null, !155, !30, !156, !29})
!155 = !DICompositeType(tag: DW_TAG_structure_type, name: "Pair", file: !3, size: 128, elements: !{})
!156 = !DICompositeType(tag: DW_TAG_structure_type, name: "Empty", file: !3, size: 0, elements: !{})
!157 = !{!151, !152}
!160 = distinct !DISubprogram(name: "contra", scope: !3, file: !3, line: 120, type: !129, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!161 = !DILocalVariable(name: "pPage", arg: 1, scope: !160, file: !3, line: 120, type: !30)
!162 = !DILocalVariable(name: "pCell", arg: 2, scope: !160, file: !3, line: 120, type: !29)
!163 = !DILocation(line: 121, scope: !160)
; void sret_only(int n, MemPage *pPage, u8 *pCell), with a struct return passed as an sret argument
!170 = distinct !DISubprogram(name: "sret_only", scope: !3, file: !3, line: 130, type: !175, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !176)
!171 = !DILocalVariable(name: "n", arg: 1, scope: !170, file: !3, line: 130, type: !10)
!172 = !DILocalVariable(name: "pPage", arg: 2, scope: !170, file: !3, line: 130, type: !30)
!173 = !DILocalVariable(name: "pCell", arg: 3, scope: !170, file: !3, line: 130, type: !29)
!174 = !DILocation(line: 131, scope: !170)
!175 = !DISubroutineType(types: !{null, !10, !30, !29})
!176 = !{!171, !172, !173}

!300 = distinct !DISubprogram(name: "phi_owner_store", scope: !3, file: !3, line: 300, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!301 = !DILocalVariable(name: "p1", arg: 1, scope: !300, file: !3, line: 300, type: !30)
!302 = !DILocalVariable(name: "p2", arg: 2, scope: !300, file: !3, line: 300, type: !30)
!303 = !DILocation(line: 301, scope: !300)
!305 = distinct !DISubprogram(name: "phi_field_store", scope: !3, file: !3, line: 305, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!306 = !DILocalVariable(name: "p1", arg: 1, scope: !305, file: !3, line: 305, type: !30)
!307 = !DILocalVariable(name: "p2", arg: 2, scope: !305, file: !3, line: 305, type: !30)
!308 = !DILocation(line: 306, scope: !305)
!310 = distinct !DISubprogram(name: "phi_excluded", scope: !3, file: !3, line: 310, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!311 = !DILocalVariable(name: "b1", arg: 1, scope: !310, file: !3, line: 310, type: !28)
!312 = !DILocalVariable(name: "b2", arg: 2, scope: !310, file: !3, line: 310, type: !28)
!313 = !DILocation(line: 311, scope: !310)

;--- version.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @unknown()
declare void @unknown_ptr(ptr)
declare i64 @strlen(ptr)
declare void @llvm.dbg.value(metadata, metadata, metadata)
declare void @llvm.dbg.declare(metadata, metadata, metadata)
declare void @__tsan_disable()

@g = global i32 0

; One test at entry picks the copy: the guarded copy (the function as it
; was) tests; the plain copy keeps the plain check and no test.
; CHECK-LABEL: define i32 @v_simple(
; CHECK-NOT: __tsan_lo_obj_latch
; CHECK: %tsan.loobj.entry = load i32, ptr {{.*}}, !nosanitize
; CHECK-NEXT: [[Z:%.*]] = icmp eq i32 %tsan.loobj.entry, 0
; CHECK-NEXT: br i1 [[Z]], label %tsan.lo.guarded.lo.plain, label %tsan.lo.guarded
; CHECK: tsan.lo.guarded:
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read4(ptr %nc)
; CHECK: tsan.lo.guarded.lo.plain:
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read4(ptr %nc.lo.plain)
; CHECK-NEXT: load i32, ptr %nc.lo.plain
; CHECK: ret i32
; NOCOPY-LABEL: define i32 @v_simple(
; NOCOPY-NOT: tsan.loobj.entry
; NOCOPY: call i32 @__tsan_lo_obj_held(
; NOCOPY-NOT: .lo.plain
; NOCOPY: ret i32
; NOVER-LABEL: define i32 @v_simple(
; NOVER-NOT: tsan.loobj.entry
; NOVER: call i32 @__tsan_lo_obj_held(
; NOVER-NOT: tsan.lo.guarded
; NOVER: ret i32
; LATCH-LABEL: define i32 @v_simple(
; LATCH-SAME: #[[VS:[0-9]+]]
; LATCH: tsan.lo.guarded:
; LATCH: call void @__tsan_lo_obj_latch()
; LATCH: call i32 @__tsan_lo_obj_held(
; LATCH: tsan.lo.guarded.lo.plain:
; LATCH: call void @__tsan_lo_obj_latch()
; LATCH: ret i32
define i32 @v_simple(ptr %pPage) sanitize_thread !dbg !40 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !43, metadata !DIExpression()), !dbg !44
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !44
  %a = load i32, ptr %nc, align 4, !dbg !44
  ret i32 %a, !dbg !44
}

; A call that may take a lock between two guarded accesses: the plain copy
; goes on without a test, the guarded copy tests again after the call.
; CHECK-LABEL: define i32 @v_call(
; CHECK: %tsan.loobj.entry
; CHECK: tsan.lo.guarded:
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: {{call|invoke}} void @unknown()
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: tsan.lo.guarded.lo.plain:
; CHECK-NOT: tsan.loobj
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: {{call|invoke}} void @unknown()
; CHECK-NOT: tsan.loobj
; CHECK-NOT: __tsan_lo_obj_held
; CHECK: call void @__tsan_read4(ptr %nc.lo.plain)
; CHECK: ret i32
; LATCH-LABEL: define i32 @v_call(
; LATCH-NOT: __tsan_lo_obj_latch
; LATCH: ret i32
; NOCOPY-LABEL: define i32 @v_call(
; NOCOPY: %tsan.loobj.entry
; NOCOPY: tsan.lo.guarded.lo.plain:
; VCOMBO-LABEL: define i32 @v_call(
; VCOMBO: %tsan.loobj.entry
; VCOMBO: call i32 @__tsan_lo_obj_held(
; VCOMBO: ret i32
define i32 @v_call(ptr %pPage) sanitize_thread !dbg !50 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !51, metadata !DIExpression()), !dbg !52
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !52
  %a = load i32, ptr %nc, align 4, !dbg !52
  call void @unknown(), !dbg !52
  %b = load i32, ptr %nc, align 4, !dbg !52
  %s = add i32 %a, %b, !dbg !52
  ret i32 %s, !dbg !52
}

; A function that calls __tsan_disable gets no plain copy: the disable
; counter runs over the blocks in layout order, and a region left open would
; reach into the plain copy (audit A25, finding 1). Its accesses keep the v1
; shape, and the store to @g its check.
; CHECK-LABEL: define i32 @v_disable(
; CHECK-NOT: tsan.loobj.entry
; CHECK-NOT: .lo.plain
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_write4(ptr @g)
; CHECK-NOT: .lo.plain
; CHECK: ret i32
define i32 @v_disable(ptr %pPage) sanitize_thread !dbg !90 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !91, metadata !DIExpression()), !dbg !92
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !92
  %a = load i32, ptr %nc, align 4, !dbg !92
  store i32 1, ptr @g, align 4, !dbg !92
  call void @__tsan_disable(), !dbg !92
  ret i32 %a, !dbg !92
}

; A store to the lock field in the plain copy clears the cached owner right
; after it too (A24b, N1).
; CHECK-LABEL: define i32 @v_lock_store(
; CHECK: tsan.lo.guarded.lo.plain:
; CHECK: store ptr %m, ptr %mu.lo.plain
; CHECK-NEXT: [[C:%[0-9]+]] = call ptr @llvm.threadlocal.address.p0(ptr @__tsan_lo_obj_cached_owner)
; CHECK-NEXT: store ptr null, ptr [[C]]
; CHECK: ret i32
define i32 @v_lock_store(ptr %pBt, ptr %m) sanitize_thread !dbg !95 {
entry:
  call void @llvm.dbg.value(metadata ptr %pBt, metadata !96, metadata !DIExpression()), !dbg !97
  %x = getelementptr inbounds i8, ptr %pBt, i64 20, !dbg !97
  %a = load i32, ptr %x, align 4, !dbg !97
  %mu = getelementptr inbounds i8, ptr %pBt, i64 8, !dbg !97
  store ptr %m, ptr %mu, align 8, !dbg !97
  ret i32 %a, !dbg !97
}

; The allocas and their declares stay in the entry block, once, shared by
; both copies.
; CHECK-LABEL: define i32 @v_alloca(
; CHECK: %buf = alloca i32
; CHECK: {{llvm.dbg.declare|#dbg_declare}}
; CHECK: %tsan.loobj.entry
; CHECK-NOT: {{alloca|llvm.dbg.declare|#dbg_declare}}
; CHECK: ret i32
; CHECK-NOT: {{alloca|llvm.dbg.declare|#dbg_declare}}
; CHECK: ret i32
define i32 @v_alloca(ptr %pPage) sanitize_thread !dbg !70 {
entry:
  %buf = alloca i32, align 4
  call void @llvm.dbg.declare(metadata ptr %buf, metadata !73, metadata !DIExpression()), !dbg !72
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !71, metadata !DIExpression()), !dbg !72
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !72
  %a = load i32, ptr %nc, align 4, !dbg !72
  store i32 %a, ptr %buf, align 4, !dbg !72
  call void @unknown_ptr(ptr %buf), !dbg !72
  %b = load i32, ptr %buf, align 4, !dbg !72
  %c = load i32, ptr %nc, align 4, !dbg !72
  %s = add i32 %b, %c, !dbg !72
  ret i32 %s, !dbg !72
}

; A function with copies says so, for capture tracking's use limit (each
; static alloca has its uses once per copy).
; CHECK: attributes #{{[0-9]+}} = { {{.*}}"tsan-lo-obj-copies"="2"

; The latch writes runtime state the module names (the cached owner, the
; private epoch with a release): no memory or nosync attribute. The latched
; function is kept from being inlined.
; LATCH: declare void @__tsan_lo_obj_latch() #[[LA:[0-9]+]]
; LATCH-DAG: attributes #[[LA]] = { nounwind willreturn }
; LATCH-DAG: attributes #[[VS]] = { {{.*}}noinline
; LATCHMISSING: latch function 'nowhere' is not defined in this module, whose objects the spec guards

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!1, !2}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "hand-written", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !4)
!1 = !{i32 7, !"Dwarf Version", i32 5}
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DIFile(filename: "btree.c", directory: "/t")
!4 = !{!11, !23}
!10 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!9 = !DIBasicType(name: "unsigned char", size: 8, encoding: DW_ATE_unsigned_char)
; struct BtShared { void *pad; sqlite3_mutex *mutex; int nRef; int x; }
!11 = !DICompositeType(tag: DW_TAG_structure_type, name: "BtShared", file: !3, size: 192, elements: !12)
!12 = !{!13, !14, !15, !16}
!13 = !DIDerivedType(tag: DW_TAG_member, name: "pad", scope: !11, file: !3, baseType: !17, size: 64)
!14 = !DIDerivedType(tag: DW_TAG_member, name: "mutex", scope: !11, file: !3, baseType: !17, size: 64, offset: 64)
!15 = !DIDerivedType(tag: DW_TAG_member, name: "nRef", scope: !11, file: !3, baseType: !10, size: 32, offset: 128)
!16 = !DIDerivedType(tag: DW_TAG_member, name: "x", scope: !11, file: !3, baseType: !10, size: 32, offset: 160)
!17 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
; struct MemPage { BtShared *pBt; u8 *aData; int nCell; }
!23 = !DICompositeType(tag: DW_TAG_structure_type, name: "MemPage", file: !3, size: 192, elements: !24)
!24 = !{!25, !26, !27}
!25 = !DIDerivedType(tag: DW_TAG_member, name: "pBt", scope: !23, file: !3, baseType: !28, size: 64)
!26 = !DIDerivedType(tag: DW_TAG_member, name: "aData", scope: !23, file: !3, baseType: !29, size: 64, offset: 64)
!27 = !DIDerivedType(tag: DW_TAG_member, name: "nCell", scope: !23, file: !3, baseType: !10, size: 32, offset: 128)
!28 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !11, size: 64)
!29 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !9, size: 64)
!30 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !23, size: 64)
!32 = !DISubroutineType(types: !33)
!33 = !{!10, !30}

!40 = distinct !DISubprogram(name: "v_simple", scope: !3, file: !3, line: 10, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!43 = !DILocalVariable(name: "pPage", arg: 1, scope: !40, file: !3, line: 10, type: !30)
!44 = !DILocation(line: 11, scope: !40)
!50 = distinct !DISubprogram(name: "v_call", scope: !3, file: !3, line: 20, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!51 = !DILocalVariable(name: "pPage", arg: 1, scope: !50, file: !3, line: 20, type: !30)
!52 = !DILocation(line: 21, scope: !50)
!70 = distinct !DISubprogram(name: "v_alloca", scope: !3, file: !3, line: 50, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!71 = !DILocalVariable(name: "pPage", arg: 1, scope: !70, file: !3, line: 50, type: !30)
!72 = !DILocation(line: 51, scope: !70)
!73 = !DILocalVariable(name: "buf", scope: !70, file: !3, line: 51, type: !10)
!90 = distinct !DISubprogram(name: "v_disable", scope: !3, file: !3, line: 60, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!91 = !DILocalVariable(name: "pPage", arg: 1, scope: !90, file: !3, line: 60, type: !30)
!92 = !DILocation(line: 61, scope: !90)
!95 = distinct !DISubprogram(name: "v_lock_store", scope: !3, file: !3, line: 70, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!96 = !DILocalVariable(name: "pBt", arg: 1, scope: !95, file: !3, line: 70, type: !28)
!97 = !DILocation(line: 71, scope: !95)

;--- latchinline.ll
; A copy of the latched function inlined before the pass has no call.
; LATCHINL: latch function 'v_callee' is inlined into 'v_caller', where it would not set the latch; mark it noinline
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0

define void @v_callee() sanitize_thread !dbg !10 {
  ret void, !dbg !12
}

define i32 @v_caller() sanitize_thread !dbg !11 {
  %x = load i32, ptr @g, align 4, !dbg !13
  ret i32 %x, !dbg !14
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!1, !2}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "hand-written", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !{i32 7, !"Dwarf Version", i32 5}
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DIFile(filename: "latch.c", directory: "/t")
!4 = !DISubroutineType(types: !{null})
!10 = distinct !DISubprogram(name: "v_callee", scope: !3, file: !3, line: 1, type: !4, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!11 = distinct !DISubprogram(name: "v_caller", scope: !3, file: !3, line: 5, type: !4, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!12 = !DILocation(line: 2, scope: !10)
!13 = !DILocation(line: 2, scope: !10, inlinedAt: !14)
!14 = !DILocation(line: 6, scope: !11)
