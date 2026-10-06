; -tsan-evconf-fields: with -tsan-evconf-spec, a load of a struct's
; owner-reads field (conn.state at 20, conn.thread at 456) is checked only
; while the guard says a hand-off path may be active, like a covered access;
; a write to the field always is. The foreign readers the spec names, and every
; function they reach by a call (direct; through a pointer, every
; address-taken function of the call's type; after an external call that may
; call back, every address-taken function), keep their loads checked. So does
; every function that holds a member's code (a member inlined into it, whatever
; its loads' own debug locations say), and every function inlined into a
; member is a member where a unit keeps it out of line. The whole-program pass
; computes that set and writes it to the summary, its count last; a unit takes
; it from there, and without it, or with a count that does not match, guards no
; such load. Cases (wp.ll):
;   owner_state      the read guarded
;   owner_write      the write checked
;   owner_thread     the pointer field's load guarded; a load through the
;                    pointer it gives is not (field-only)
;   owner_rmw        a read-modify-write: only the write remains, checked
;   stats_reader     a foreign reader: checked; helper2 is inlined into it
;   helper_read      called by it: checked
;   stats_pick       called by it, returns its conn (the report's escape line)
;   cb_read          address-taken, of the type of its indirect call: checked
;   cb_other         address-taken, of another type: guarded; a member when
;                    stats_reader calls an external that may call back (MYSTERY)
;                    unless the spec says it calls none
;   inlined_into     a foreign reader's load inlined here: checked
;   merged_host      a foreign reader inlined here, and a load whose merged
;                    location shows only the host: both checked
;   nodebug          no debug location: checked
;   other_fields     another struct's field, and a field not listed: checked
;   publish          stores a conn pointer in a global (the report's sink)
;   owner_addr       passes a field's address to an external (the report's addr)
;   gep_base         a conn pointer that may be an interior pointer (the
;                    report's opaque source)
; unit.ll, compiled per unit with the summary: helper_read, helper2 (in the set:
; inlined into a member in the whole program) and merged_unit (a member's code
; inlined) stay checked, owner_unit is guarded; without the summary, or with one
; cut short, nothing is guarded and the compile says so. A foreign-reader the
; program does not have, or removal-mode dominance elimination, turns the
; claim off.

; RUN: rm -rf %t && split-file %s %t && mkdir -p %t/sum %t/none %t/cut %t/ghost %t/rmde %t/mys %t/mysok
; RUN: opt < %t/wp.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-fields -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -tsan-evconf-fields-report=%t/report.txt -S | FileCheck %s --check-prefix=WP
; RUN: FileCheck %s --check-prefix=SUM < %t/sum/evconf_summary.txt
; RUN: FileCheck %s --check-prefix=REP < %t/report.txt
; RUN: opt < %t/wp.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/none -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=OFF
; RUN: FileCheck %s --check-prefix=NOSET < %t/none/evconf_summary.txt
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-fields -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=UNIT
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-fields -tsan-summary-dir=%t/none -tsan-summary-id=t1 -S 2>%t/unitwarn.txt | FileCheck %s --check-prefix=OFF
; RUN: FileCheck %s --check-prefix=UNITWARN < %t/unitwarn.txt
; RUN: head -n -1 %t/sum/evconf_summary.txt > %t/cut/evconf_summary.txt
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-fields -tsan-summary-dir=%t/cut -tsan-summary-id=t1 -S 2>%t/cutwarn.txt | FileCheck %s --check-prefix=OFF
; RUN: FileCheck %s --check-prefix=UNITWARN < %t/cutwarn.txt
; RUN: opt < %t/wp.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec-ghost.txt -tsan-evconf-fields -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/ghost -tsan-summary-id=t1 -S 2>%t/ghostwarn.txt | FileCheck %s --check-prefix=OFF
; RUN: FileCheck %s --check-prefix=GHOST < %t/ghostwarn.txt
; RUN: FileCheck %s --check-prefix=NOSET < %t/ghost/evconf_summary.txt
; RUN: opt < %t/wp.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-fields -tsan-use-dominance-analysis -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/rmde -tsan-summary-id=t1 -S 2>%t/rmdewarn.txt | FileCheck %s --check-prefix=OFF
; RUN: FileCheck %s --check-prefix=RMDE < %t/rmdewarn.txt
; RUN: sed 's/^; MYSTERY //' %t/wp.ll > %t/wp-mys.ll
; RUN: opt < %t/wp-mys.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-fields -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/mys -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=MYS
; RUN: FileCheck %s --check-prefix=MYSSUM < %t/mys/evconf_summary.txt
; RUN: cat %t/spec.txt %t/cbfree.txt > %t/spec-cbfree.txt
; RUN: opt < %t/wp-mys.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec-cbfree.txt -tsan-evconf-fields -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/mysok -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=MYSOK
; RUN: FileCheck %s --check-prefix=SUM < %t/mysok/evconf_summary.txt

; WP-LABEL: define i32 @owner_state(
; WP:       call void @__tsan_read4(ptr %sp)
; WP:       %s = load i32, ptr %sp, align 4, {{.*}}!tsan.evconf
; WP-LABEL: define void @owner_write(
; WP-NOT:   !tsan.evconf
; WP:       call void @__tsan_write4(ptr %sp)
; WP-LABEL: define i32 @owner_thread(
; WP:       %t = load ptr, ptr %tp, align 8, {{.*}}!tsan.evconf
; WP-NOT:   !tsan.evconf
; WP:       call void @__tsan_read4(ptr %t)
; WP-LABEL: define void @owner_rmw(
; WP-NOT:   !tsan.evconf
; WP:       call void @__tsan_write4(ptr %sp)
; WP-LABEL: define i32 @stats_reader(
; WP-NOT:   !tsan.evconf
; WP:       ret i32
; WP-LABEL: define i32 @helper_read(
; WP-NOT:   !tsan.evconf
; WP:       call void @__tsan_read4(ptr %sp)
; WP-LABEL: define ptr @stats_pick(
; WP-NOT:   !tsan.evconf
; WP:       ret ptr
; WP-LABEL: define void @cb_read(
; WP-NOT:   !tsan.evconf
; WP:       call void @__tsan_read4(ptr %sp)
; WP-LABEL: define void @cb_other(
; WP:       %s = load i32, ptr %sp, align 4, {{.*}}!tsan.evconf
; WP-LABEL: define i32 @inlined_into(
; WP-NOT:   !tsan.evconf
; WP:       call void @__tsan_read4(ptr %sp)
; WP-LABEL: define i32 @merged_host(
; WP-NOT:   !tsan.evconf
; WP:       ret i32
; WP-LABEL: define i32 @nodebug(
; WP-NOT:   !tsan.evconf
; WP:       call void @__tsan_read4(ptr %sp)
; WP-LABEL: define i32 @other_fields(
; WP-NOT:   !tsan.evconf
; WP:       ret i32

; OFF-NOT: !tsan.evconf

; SUM:      evconf-foreign cb_read
; SUM-NEXT: evconf-foreign helper2
; SUM-NEXT: evconf-foreign helper_read
; SUM-NEXT: evconf-foreign inlined_into
; SUM-NEXT: evconf-foreign merged_host
; SUM-NEXT: evconf-foreign stats_pick
; SUM-NEXT: evconf-foreign stats_reader
; SUM-NEXT: evconf-foreign-set 7
; NOSET-NOT: evconf-foreign

; REP-DAG: foreign stats_reader
; REP-DAG: foreign helper2
; REP-DAG: foreign merged_host
; REP-DAG: writer conn 20 owner_write
; REP-DAG: writer conn 20 owner_rmw
; REP-DAG: sink global:gconn publish
; REP-DAG: source global:gconn cb_other
; REP-DAG: escape return stats_pick
; REP-DAG: addr 20 call takes_addr 0 owner_addr
; REP-DAG: source gep gep_base
; REP-NOT: writer conn 20 stats_reader

; UNIT-LABEL: define i32 @owner_unit(
; UNIT:       %s = load i32, ptr %sp, align 4, {{.*}}!tsan.evconf
; UNIT-LABEL: define i32 @helper_read(
; UNIT-NOT:   !tsan.evconf
; UNIT:       call void @__tsan_read4(ptr %sp)
; UNIT-LABEL: define i32 @helper2(
; UNIT-NOT:   !tsan.evconf
; UNIT:       call void @__tsan_read4(ptr %sp)
; UNIT-LABEL: define i32 @merged_unit(
; UNIT-NOT:   !tsan.evconf
; UNIT:       ret i32
; UNITWARN: warning: -tsan-evconf-fields: no foreign set in evconf_summary.txt; no owner-reads load is guarded
; GHOST: warning: -tsan-evconf-spec: foreign-reader ghost_reader is not in the program; no owner-reads load is guarded
; RMDE: warning: -tsan-evconf-fields needs -tsan-de-verified with the dominance analysis; no owner-reads load is guarded

; MYS-LABEL: define void @cb_other(
; MYS-NOT:   !tsan.evconf
; MYS:       ret void
; MYSSUM: evconf-foreign cb_other
; MYSSUM: evconf-foreign-set 8
; MYSOK-LABEL: define void @cb_other(
; MYSOK:       %s = load i32, ptr %sp, align 4, {{.*}}!tsan.evconf

;--- spec.txt
struct conn
field 168
owner-reads 20
owner-reads 456
foreign-reader stats_reader
guard-zero settings 228 4
guard-null ext_storage
latch logger_add_watcher

;--- spec-ghost.txt
struct conn
field 168
owner-reads 20
foreign-reader ghost_reader
guard-zero settings 228 4
guard-null ext_storage
latch logger_add_watcher

;--- cbfree.txt
callback-free mystery

;--- ext.txt
# tsan-external-symbols v1

;--- wp.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@settings = global [256 x i8] zeroinitializer
@ext_storage = global ptr null
@__tsan_evconf_latch = weak global i32 0, align 4
@gconn = global ptr null
@fpslot = global ptr @cb_read
@fpother = global ptr @cb_other

declare void @logger_add_watcher()
declare void @takes_addr(ptr)
declare void @mystery(ptr)

define i32 @owner_state(ptr %c) nounwind sanitize_thread !dbg !10 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !11
  ret i32 %s
}

define void @owner_write(ptr %c, i32 %v) nounwind sanitize_thread !dbg !38 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  store i32 %v, ptr %sp, align 4, !tbaa !24, !dbg !39
  ret void
}

define i32 @owner_thread(ptr %c) nounwind sanitize_thread !dbg !12 {
  %tp = getelementptr inbounds i8, ptr %c, i64 456
  %t = load ptr, ptr %tp, align 8, !tbaa !25, !dbg !13
  %x = load i32, ptr %t, align 4, !tbaa !27, !dbg !13
  ret i32 %x
}

define void @owner_rmw(ptr %c) nounwind sanitize_thread !dbg !14 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !15
  %s1 = add i32 %s, 1
  store i32 %s1, ptr %sp, align 4, !tbaa !24, !dbg !15
  ret void
}

define i32 @stats_reader(ptr %c, ptr %d) nounwind sanitize_thread !dbg !16 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !17
  %h = call i32 @helper_read(ptr %d), !dbg !17
  %fp = load ptr, ptr @fpslot, align 8, !dbg !17
  call void %fp(ptr %d), !dbg !17
  %p = call ptr @stats_pick(ptr %d), !dbg !17
  %sp2 = getelementptr inbounds i8, ptr %p, i64 20
  %h2 = load i32, ptr %sp2, align 4, !tbaa !24, !dbg !51
; MYSTERY   call void @mystery(ptr %d), !dbg !17
  %r = add i32 %s, %h
  %r2 = add i32 %r, %h2
  ret i32 %r2
}

define i32 @helper_read(ptr %c) nounwind sanitize_thread !dbg !18 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !19
  ret i32 %s
}

define ptr @stats_pick(ptr %c) nounwind sanitize_thread !dbg !52 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !53
  ret ptr %c
}

define void @cb_read(ptr %c) nounwind sanitize_thread !dbg !20 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %v = load i32, ptr %sp, align 4, !tbaa !24, !dbg !21
  ret void
}

define void @cb_other(i32 %n) nounwind sanitize_thread !dbg !22 {
  %c = load ptr, ptr @gconn, align 8, !dbg !23
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !23
  ret void
}

define i32 @inlined_into(ptr %c) nounwind sanitize_thread !dbg !30 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !32
  ret i32 %s
}

define i32 @merged_host(ptr %c, ptr %d) nounwind sanitize_thread !dbg !54 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %a = load i32, ptr %sp, align 4, !tbaa !24, !dbg !56
  %dp = getelementptr inbounds i8, ptr %d, i64 20
  %b = load i32, ptr %dp, align 4, !tbaa !24, !dbg !55
  %r = add i32 %a, %b
  ret i32 %r
}

define i32 @nodebug(ptr %c) nounwind sanitize_thread {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24
  ret i32 %s
}

define i32 @other_fields(ptr %c, ptr %o) nounwind sanitize_thread !dbg !33 {
  %sp = getelementptr inbounds i8, ptr %c, i64 24
  %a = load i32, ptr %sp, align 4, !tbaa !28, !dbg !34
  %b = load i32, ptr %o, align 4, !tbaa !29, !dbg !34
  %r = add i32 %a, %b
  ret i32 %r
}

define void @publish(ptr %c) nounwind sanitize_thread !dbg !35 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !36
  store ptr %c, ptr @gconn, align 8, !tbaa !37, !dbg !36
  ret void
}

define void @owner_addr(ptr %c) nounwind sanitize_thread !dbg !57 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !58
  call void @takes_addr(ptr %sp), !dbg !58
  ret void
}

define i32 @gep_base(ptr %c, ptr %d, i1 %b) nounwind sanitize_thread !dbg !59 {
  %g = getelementptr inbounds i8, ptr %d, i64 8
  %p = select i1 %b, ptr %g, ptr %c
  %sp = getelementptr inbounds i8, ptr %p, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !60
  ret i32 %s
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "wp.c", directory: "/src")
!3 = !{i32 2, !"Debug Info Version", i32 3}
!10 = distinct !DISubprogram(name: "owner_state", scope: !1, file: !1, line: 1, unit: !0, spFlags: DISPFlagDefinition)
!11 = !DILocation(line: 2, column: 3, scope: !10)
!38 = distinct !DISubprogram(name: "owner_write", scope: !1, file: !1, line: 3, unit: !0, spFlags: DISPFlagDefinition)
!39 = !DILocation(line: 4, column: 3, scope: !38)
!12 = distinct !DISubprogram(name: "owner_thread", scope: !1, file: !1, line: 5, unit: !0, spFlags: DISPFlagDefinition)
!13 = !DILocation(line: 6, column: 3, scope: !12)
!14 = distinct !DISubprogram(name: "owner_rmw", scope: !1, file: !1, line: 9, unit: !0, spFlags: DISPFlagDefinition)
!15 = !DILocation(line: 10, column: 3, scope: !14)
!16 = distinct !DISubprogram(name: "stats_reader", scope: !1, file: !1, line: 13, unit: !0, spFlags: DISPFlagDefinition)
!17 = !DILocation(line: 14, column: 3, scope: !16)
!18 = distinct !DISubprogram(name: "helper_read", scope: !1, file: !1, line: 17, unit: !0, spFlags: DISPFlagDefinition)
!19 = !DILocation(line: 18, column: 3, scope: !18)
!20 = distinct !DISubprogram(name: "cb_read", scope: !1, file: !1, line: 21, unit: !0, spFlags: DISPFlagDefinition)
!21 = !DILocation(line: 22, column: 3, scope: !20)
!22 = distinct !DISubprogram(name: "cb_other", scope: !1, file: !1, line: 25, unit: !0, spFlags: DISPFlagDefinition)
!23 = !DILocation(line: 26, column: 3, scope: !22)
!30 = distinct !DISubprogram(name: "inlined_into", scope: !1, file: !1, line: 29, unit: !0, spFlags: DISPFlagDefinition)
!31 = !DILocation(line: 30, column: 3, scope: !30)
!32 = !DILocation(line: 14, column: 3, scope: !16, inlinedAt: !31)
!33 = distinct !DISubprogram(name: "other_fields", scope: !1, file: !1, line: 33, unit: !0, spFlags: DISPFlagDefinition)
!34 = !DILocation(line: 34, column: 3, scope: !33)
!35 = distinct !DISubprogram(name: "publish", scope: !1, file: !1, line: 37, unit: !0, spFlags: DISPFlagDefinition)
!36 = !DILocation(line: 38, column: 3, scope: !35)
!50 = distinct !DISubprogram(name: "helper2", scope: !1, file: !1, line: 41, unit: !0, spFlags: DISPFlagDefinition)
!51 = !DILocation(line: 42, column: 3, scope: !50, inlinedAt: !17)
!52 = distinct !DISubprogram(name: "stats_pick", scope: !1, file: !1, line: 45, unit: !0, spFlags: DISPFlagDefinition)
!53 = !DILocation(line: 46, column: 3, scope: !52)
!54 = distinct !DISubprogram(name: "merged_host", scope: !1, file: !1, line: 49, unit: !0, spFlags: DISPFlagDefinition)
!55 = !DILocation(line: 50, column: 3, scope: !54)
!56 = !DILocation(line: 14, column: 3, scope: !16, inlinedAt: !55)
!57 = distinct !DISubprogram(name: "owner_addr", scope: !1, file: !1, line: 53, unit: !0, spFlags: DISPFlagDefinition)
!58 = !DILocation(line: 54, column: 3, scope: !57)
!59 = distinct !DISubprogram(name: "gep_base", scope: !1, file: !1, line: 57, unit: !0, spFlags: DISPFlagDefinition)
!60 = !DILocation(line: 58, column: 3, scope: !59)
!40 = !{!"Simple C/C++ TBAA"}
!41 = !{!"omnipotent char", !40, i64 0}
!42 = !{!"int", !41, i64 0}
!43 = !{!"any pointer", !41, i64 0}
!44 = !{!"conn", !42, i64 20, !42, i64 24, !43, i64 456}
!24 = !{!44, !42, i64 20}
!25 = !{!44, !43, i64 456}
!45 = !{!"thread", !42, i64 0}
!27 = !{!45, !42, i64 0}
!28 = !{!44, !42, i64 24}
!46 = !{!"other", !42, i64 20}
!29 = !{!46, !42, i64 20}
!37 = !{!43, !43, i64 0}

;--- unit.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@settings = global [256 x i8] zeroinitializer
@ext_storage = global ptr null
@__tsan_evconf_latch = weak global i32 0, align 4

define i32 @owner_unit(ptr %c) nounwind sanitize_thread !dbg !10 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !11
  ret i32 %s
}

define i32 @helper_read(ptr %c) nounwind sanitize_thread !dbg !18 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !19
  ret i32 %s
}

define i32 @helper2(ptr %c) nounwind sanitize_thread !dbg !50 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %s = load i32, ptr %sp, align 4, !tbaa !24, !dbg !51
  ret i32 %s
}

define i32 @merged_unit(ptr %c, ptr %d) nounwind sanitize_thread !dbg !54 {
  %sp = getelementptr inbounds i8, ptr %c, i64 20
  %a = load i32, ptr %sp, align 4, !tbaa !24, !dbg !56
  %dp = getelementptr inbounds i8, ptr %d, i64 20
  %b = load i32, ptr %dp, align 4, !tbaa !24, !dbg !55
  %r = add i32 %a, %b
  ret i32 %r
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "unit.c", directory: "/src")
!3 = !{i32 2, !"Debug Info Version", i32 3}
!10 = distinct !DISubprogram(name: "owner_unit", scope: !1, file: !1, line: 1, unit: !0, spFlags: DISPFlagDefinition)
!11 = !DILocation(line: 2, column: 3, scope: !10)
!16 = distinct !DISubprogram(name: "stats_reader", scope: !1, file: !1, line: 13, unit: !0, spFlags: DISPFlagDefinition)
!18 = distinct !DISubprogram(name: "helper_read", scope: !1, file: !1, line: 17, unit: !0, spFlags: DISPFlagDefinition)
!19 = !DILocation(line: 18, column: 3, scope: !18)
!50 = distinct !DISubprogram(name: "helper2", scope: !1, file: !1, line: 41, unit: !0, spFlags: DISPFlagDefinition)
!51 = !DILocation(line: 42, column: 3, scope: !50)
!54 = distinct !DISubprogram(name: "merged_unit", scope: !1, file: !1, line: 49, unit: !0, spFlags: DISPFlagDefinition)
!55 = !DILocation(line: 50, column: 3, scope: !54)
!56 = !DILocation(line: 14, column: 3, scope: !16, inlinedAt: !55)
!40 = !{!"Simple C/C++ TBAA"}
!41 = !{!"omnipotent char", !40, i64 0}
!42 = !{!"int", !41, i64 0}
!44 = !{!"conn", !42, i64 20}
!24 = !{!44, !42, i64 20}
