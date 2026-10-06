; LO-OBJ-G with private directives (G-EA): an owner whose lock pointer is
; null was never published, so the accesses its objects guard go unchecked
; while the directives' conditions hold (a global's field non-zero, a global
; null), and the owner and the root come from the calling thread (the
; runtime's part). No plain copies, and every test runs (a thread with
; private owners holds no mutex).
;
; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/priv.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/private.spec -S | FileCheck %t/priv.ll
; RUN: opt < %t/priv.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/private.spec -tsan-use-dominance-analysis \
; RUN:   -tsan-use-loop-peeling=true -tsan-use-escape-analysis-global \
; RUN:   -tsan-use-lock-ownership -tsan-use-single-threaded -tsan-use-swmr \
; RUN:   -tsan-de-verified -S | FileCheck %t/priv.ll --check-prefix=COMBO
;
; Without the directive, LO-OBJ-G as before (plain copies, the held test).
; RUN: opt < %t/priv.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/pointer.spec -S | FileCheck %t/priv.ll --check-prefix=NOPRIV
; In private mode a constructor tells the runtime so, before any thread
; starts (the free path's fence); without private directives there is none.
; RUN: opt < %t/priv.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/private.spec -S | FileCheck %t/priv.ll --check-prefix=CTOR
; RUN: opt < %t/priv.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/pointer.spec -S | FileCheck %t/priv.ll --check-prefix=NOCTOR \
; RUN:   --implicit-check-not=__tsan_lo_obj_private_enable
;
; A unit that cannot name a condition, or whose field is not an integer:
; nothing is private there, and the tests are LO-OBJ-G's (no private fast
; path).
; RUN: opt < %t/noglobal.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/private.spec -S | FileCheck %t/noglobal.ll
; RUN: opt < %t/priv.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/ptrfield.spec -S | FileCheck %t/noglobal.ll
;
; Malformed: a private directive of an unknown kind.
; RUN: not opt < %t/priv.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/badprivate.spec -disable-output 2>&1 \
; RUN:   | FileCheck %t/priv.ll --check-prefix=BADPRIV

;--- private.spec
lock BtShared mutex
root BtShared owner self
root MemPage owner pBt
bytes MemPage aData
private nonzero pcache1_g separateCache
private null g_list

;--- pointer.spec
lock BtShared mutex
root BtShared owner self
root MemPage owner pBt
bytes MemPage aData

;--- ptrfield.spec
lock BtShared mutex
root BtShared owner self
root MemPage owner pBt
private nonzero pcache1_g pFirst

;--- badprivate.spec
lock BtShared mutex
root BtShared owner self
private maybe pcache1_g separateCache

;--- priv.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @llvm.dbg.value(metadata, metadata, metadata)

@pcache1_g = internal global { i32, i32, ptr } zeroinitializer, align 8, !dbg !60
@g_list = global ptr null, align 8

; Every spec gets tsan.loobj.ctor (__tsan_lo_obj_enable, lo-obj-enable.ll); private mode adds its own.
; CTOR: @llvm.global_ctors = appending global [3 x { i32, ptr, ptr }] {{.*}}@tsan.module_ctor{{.*}}@tsan.loobj.ctor{{.*}}@tsan.loobj.private_ctor
; CTOR: @__tsan_lo_obj_cached_proots = external thread_local(initialexec) global [8 x i64]
; CTOR: define internal void @tsan.loobj.private_ctor()
; CTOR: call void @__tsan_lo_obj_private_enable()
; NOCTOR: @llvm.global_ctors = appending global [2 x { i32, ptr, ptr }] {{.*}}@tsan.module_ctor{{.*}}@tsan.loobj.ctor
; NOCTOR-NOT: tsan.loobj.private_ctor

; BADPRIV: badprivate.spec:3: cannot read 'private maybe pcache1_g separateCache'

; The conditions for the runtime: {address, size, must be null}.
; CHECK: @tsan.loobj.private.conds = private constant [2 x { ptr, i64, i64 }] [{ ptr, i64, i64 } { ptr getelementptr inbounds (i8, ptr @pcache1_g, i64 4), i64 4, i64 0 }, { ptr, i64, i64 } { ptr @g_list, i64 8, i64 1 }]

; No entry test and no any-held gate. The cached private owner is trusted
; only for a root in the block cached with it (or the owner itself), under the
; epoch it was cached at, while g_list is null and the owner's lock pointer is
; still null; otherwise the runtime answers, given the conditions, the root
; and BtShared's size.
; CHECK-LABEL: define i32 @p_simple(
; CHECK-NOT: tsan.loobj.entry
; CHECK-NOT: tsan.loobj.any
; CHECK: %tsan.loobj.owner = load ptr, ptr {{.*}}, !nosanitize
; CHECK: %tsan.loobj.cached = load ptr, ptr {{.*}}, !nosanitize
; CHECK: %tsan.loobj.cachedp = load ptr, ptr {{.*}}, !nosanitize
; Four cached root blocks, all compared: the pairs at indices 0-7.
; CHECK: %tsan.loobj.prb = load i64, ptr {{.*}}, align 8{{.*}}, !nosanitize
; CHECK: %tsan.loobj.pre = load i64, ptr {{.*}}, align 8{{.*}}, !nosanitize
; CHECK: getelementptr inbounds [8 x i64], ptr %{{.*}}, i64 0, i64 6
; CHECK-NEXT: %tsan.loobj.prb{{[0-9]+}} = load i64, ptr {{.*}}, align 8{{.*}}, !nosanitize
; CHECK-NEXT: getelementptr inbounds [8 x i64], ptr %{{.*}}, i64 0, i64 7
; CHECK-NEXT: %tsan.loobj.pre{{[0-9]+}} = load i64, ptr {{.*}}, align 8{{.*}}, !nosanitize
; CHECK: %tsan.loobj.proot = or i1
; CHECK: %tsan.loobj.pepoch = load i64, ptr {{.*}}, !nosanitize
; CHECK: %tsan.loobj.gepoch = load i64, ptr @__tsan_lo_obj_private_epoch, align 8{{.*}}, !nosanitize
; Each test feeds the private hit: root, epoch, the null global, the lock.
; CHECK: %tsan.loobj.pepeq = icmp eq i64 %tsan.loobj.pepoch, %tsan.loobj.gepoch
; CHECK: [[OK1:%tsan.loobj.pok[0-9]*]] = and i1 %tsan.loobj.proot, %tsan.loobj.pepeq
; CHECK: %tsan.loobj.pnull = load i64, ptr @g_list, align 1{{.*}}, !nosanitize
; CHECK: %tsan.loobj.pnullok = icmp eq i64 %tsan.loobj.pnull, 0
; CHECK: [[OK2:%tsan.loobj.pok[0-9]*]] = and i1 [[OK1]], %tsan.loobj.pnullok
; CHECK: %tsan.loobj.plock = load ptr, ptr {{.*}}, !nosanitize
; CHECK: %tsan.loobj.plockok = icmp eq ptr %tsan.loobj.plock, null
; CHECK: [[OK3:%tsan.loobj.pok[0-9]*]] = and i1 [[OK2]], %tsan.loobj.plockok
; CHECK: %tsan.loobj.hitp = phi i1 [ false, %{{.*}} ], [ [[OK3]], %{{.*}} ]
; CHECK: %tsan.loobj.hit = or i1 %{{.*}}, %tsan.loobj.hitp
; CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}
; CHECK: call i32 @__tsan_lo_obj_held_or_private(ptr %tsan.loobj.owner, i64 8, i32 1, ptr @tsan.loobj.private.conds, i64 2, ptr %pPage, i64 24)
; CHECK: call void @__tsan_read4(ptr %nc)
; CHECK-NOT: .lo.plain
; CHECK: ret i32
; COMBO-LABEL: define i32 @p_simple(
; COMBO-NOT: tsan.loobj.entry
; COMBO: call i32 @__tsan_lo_obj_held_or_private(
; COMBO: ret i32
; NOPRIV-LABEL: define i32 @p_simple(
; NOPRIV: %tsan.loobj.entry
; NOPRIV: call i32 @__tsan_lo_obj_held(
; NOPRIV-NOT: __tsan_lo_obj_held_or_private
; NOPRIV: ret i32
define i32 @p_simple(ptr %pPage) sanitize_thread !dbg !40 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !43, metadata !DIExpression()), !dbg !44
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !44
  %a = load i32, ptr %nc, align 4, !dbg !44
  ret i32 %a, !dbg !44
}

; A merged root (audit A39): a phi of two pages, each typed by its record.
; The runtime is given the phi itself as the root.
; CHECK-LABEL: define i32 @p_phi(
; The owner is read from the merged page itself (audit A39c).
; CHECK: [[G:%[^ ]+]] = getelementptr inbounds i8, ptr %r, i64 0
; CHECK-NEXT: [[OWNER:%tsan.loobj.owner[0-9]*]] = load ptr, ptr [[G]]
; CHECK: call i32 @__tsan_lo_obj_held_or_private(ptr [[OWNER]], i64 8, i32 1, ptr @tsan.loobj.private.conds, i64 2, ptr %r, i64 24)
; CHECK: call void @__tsan_read4(
; CHECK: ret i32
define i32 @p_phi(ptr %p1, ptr %p2, i1 %c) sanitize_thread !dbg !200 {
entry:
  call void @llvm.dbg.value(metadata ptr %p1, metadata !201, metadata !DIExpression()), !dbg !203
  call void @llvm.dbg.value(metadata ptr %p2, metadata !202, metadata !DIExpression()), !dbg !203
  br i1 %c, label %a, label %b, !dbg !203
a:
  br label %join, !dbg !203
b:
  br label %join, !dbg !203
join:
  %r = phi ptr [ %p1, %a ], [ %p2, %b ]
  %nc = getelementptr inbounds i8, ptr %r, i64 16, !dbg !203
  %v = load i32, ptr %nc, align 4, !dbg !203
  ret i32 %v, !dbg !203
}

; A store to the lock field clears both cached owners right after it.
; CHECK-LABEL: define i32 @p_lock_store(
; CHECK: store ptr %m, ptr %mu
; CHECK-NEXT: [[C:%[0-9]+]] = call ptr @llvm.threadlocal.address.p0(ptr @__tsan_lo_obj_cached_owner)
; CHECK-NEXT: store ptr null, ptr [[C]]
; CHECK-NEXT: [[P:%[0-9]+]] = call ptr @llvm.threadlocal.address.p0(ptr @__tsan_lo_obj_cached_private)
; CHECK-NEXT: store ptr null, ptr [[P]]
; CHECK: ret i32
define i32 @p_lock_store(ptr %pBt, ptr %m) sanitize_thread !dbg !95 {
entry:
  call void @llvm.dbg.value(metadata ptr %pBt, metadata !96, metadata !DIExpression()), !dbg !97
  %x = getelementptr inbounds i8, ptr %pBt, i64 20, !dbg !97
  %a = load i32, ptr %x, align 4, !dbg !97
  %mu = getelementptr inbounds i8, ptr %pBt, i64 8, !dbg !97
  store ptr %m, ptr %mu, align 8, !dbg !97
  ret i32 %a, !dbg !97
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!1, !2}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "hand-written", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !4, globals: !5)
!1 = !{i32 7, !"Dwarf Version", i32 5}
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DIFile(filename: "btree.c", directory: "/t")
!4 = !{!11, !23}
!5 = !{!60}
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
; static struct PCacheGlobal { int isInit; int separateCache; void *pFirst; } pcache1_g;
!60 = !DIGlobalVariableExpression(var: !61, expr: !DIExpression())
!61 = distinct !DIGlobalVariable(name: "pcache1_g", scope: !0, file: !3, line: 5, type: !62, isLocal: true, isDefinition: true)
!62 = !DICompositeType(tag: DW_TAG_structure_type, name: "PCacheGlobal", file: !3, size: 128, elements: !63)
!63 = !{!64, !65, !66}
!64 = !DIDerivedType(tag: DW_TAG_member, name: "isInit", scope: !62, file: !3, baseType: !10, size: 32)
!65 = !DIDerivedType(tag: DW_TAG_member, name: "separateCache", scope: !62, file: !3, baseType: !10, size: 32, offset: 32)
!66 = !DIDerivedType(tag: DW_TAG_member, name: "pFirst", scope: !62, file: !3, baseType: !17, size: 64, offset: 64)

!200 = distinct !DISubprogram(name: "p_phi", scope: !3, file: !3, line: 200, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!201 = !DILocalVariable(name: "p1", arg: 1, scope: !200, file: !3, line: 200, type: !30)
!202 = !DILocalVariable(name: "p2", arg: 2, scope: !200, file: !3, line: 200, type: !30)
!203 = !DILocation(line: 201, scope: !200)
!40 = distinct !DISubprogram(name: "p_simple", scope: !3, file: !3, line: 10, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!43 = !DILocalVariable(name: "pPage", arg: 1, scope: !40, file: !3, line: 10, type: !30)
!44 = !DILocation(line: 11, scope: !40)
!95 = distinct !DISubprogram(name: "p_lock_store", scope: !3, file: !3, line: 70, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!96 = !DILocalVariable(name: "pBt", arg: 1, scope: !95, file: !3, line: 70, type: !28)
!97 = !DILocation(line: 71, scope: !95)

;--- noglobal.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @llvm.dbg.value(metadata, metadata, metadata)

; CHECK-NOT: tsan.loobj.private.conds
; CHECK-LABEL: define i32 @p_simple(
; CHECK-NOT: tsan.loobj.cachedp
; CHECK-NOT: __tsan_lo_obj_held_or_private
; CHECK: call i32 @__tsan_lo_obj_held(
; CHECK: call void @__tsan_read4(ptr %nc)
define i32 @p_simple(ptr %pPage) sanitize_thread !dbg !40 {
entry:
  call void @llvm.dbg.value(metadata ptr %pPage, metadata !43, metadata !DIExpression()), !dbg !44
  %nc = getelementptr inbounds i8, ptr %pPage, i64 16, !dbg !44
  %a = load i32, ptr %nc, align 4, !dbg !44
  ret i32 %a, !dbg !44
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
!11 = !DICompositeType(tag: DW_TAG_structure_type, name: "BtShared", file: !3, size: 192, elements: !12)
!12 = !{!13, !14, !15, !16}
!13 = !DIDerivedType(tag: DW_TAG_member, name: "pad", scope: !11, file: !3, baseType: !17, size: 64)
!14 = !DIDerivedType(tag: DW_TAG_member, name: "mutex", scope: !11, file: !3, baseType: !17, size: 64, offset: 64)
!15 = !DIDerivedType(tag: DW_TAG_member, name: "nRef", scope: !11, file: !3, baseType: !10, size: 32, offset: 128)
!16 = !DIDerivedType(tag: DW_TAG_member, name: "x", scope: !11, file: !3, baseType: !10, size: 32, offset: 160)
!17 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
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
!40 = distinct !DISubprogram(name: "p_simple", scope: !3, file: !3, line: 10, type: !32, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!43 = !DILocalVariable(name: "pPage", arg: 1, scope: !40, file: !3, line: 10, type: !30)
!44 = !DILocation(line: 11, scope: !40)
