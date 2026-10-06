; Phase guard, the fixes for audit A48b (compiler delta at 0cb84284e30a). The
; accepted twins are the good modules of phase-guard-config-table.ll,
; phase-guard-lockscope.ll and phase-guard-redis-shapes.ll (helper-walk).
; - H1, the config table's member pointer, by each route that missed the
;   check: a load through a select of the field address, an entry copied into
;   another global, an integer load of the field, a constant field address
;   stored.
; - M2, a member pointer passed into a variadic function of the module.
; - M3, an excluded member's address in another field of an entry.
; - H2, an atomic exchange or compare-exchange on a lock-scoped slot.
; - L2, a lock-scoped global in a named section.
; - M1, an integer store into a startup helper's end-pointer slot.
; - A table whose IR type is a packed struct of entries (Redis's
;   static_configs, a table of unions): the entry size comes from the debug
;   info, so a variable-index read of an entry's field is seen (refused when
;   it leaks), and an excluded address in the second entry's field sits at
;   the right offset (the twin is accepted). Without the debug info such a
;   global is refused, not taken for one object.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/select.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=SELECT
; RUN: opt < %t/copy.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=COPY
; RUN: opt < %t/intload.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=INTLOAD
; RUN: opt < %t/constaddr.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=CONSTADDR
; RUN: opt < %t/vararg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=VARARG
; RUN: opt < %t/otherfield.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=OTHERFIELD
; RUN: opt < %t/xchg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=XCHG
; RUN: opt < %t/cmpxchg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=CMPXCHG
; RUN: opt < %t/section.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/ls.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=SECTION
; RUN: opt < %t/packed-leak.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/packed.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PACKEDLEAK
; RUN: opt < %t/packed-ok.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/packed.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PACKEDOK --allow-empty
; RUN: opt < %t/packed-nodbg.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/packed.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PACKEDNODBG
; RUN: opt < %t/endslot.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/aff.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=ENDSLOT

; SELECT: warning: tsan phase guard refused: remember: the member-pointer field of static_configs holds a member pointer that is stored to memory
; COPY: warning: tsan phase guard refused: save: a copy into a global may carry an entry of static_configs
; INTLOAD: warning: tsan phase guard refused: peek: the member-pointer field of static_configs is loaded as something other than a pointer
; CONSTADDR: warning: tsan phase guard refused: the member-pointer field of static_configs has its address stored
; VARARG: warning: tsan phase guard refused: logit: the member-pointer field of static_configs holds a member pointer that is passed to a function without a matching parameter, vlog
; OTHERFIELD: warning: tsan phase guard refused: the address of excluded srv.cpulist is in a global's initializer
; XCHG: warning: tsan phase guard refused: the address of lock-scoped jobs is the address of an atomic read-modify-write
; CMPXCHG: warning: tsan phase guard refused: the address of lock-scoped jobs is the address of an atomic read-modify-write
; SECTION: warning: tsan phase guard refused: the spec object jobs is reachable outside this module's IR
; PACKEDLEAK: warning: tsan phase guard refused: leak: the member-pointer field of static_configs holds a member pointer that is stored to memory
; PACKEDOK-NOT: phase guard refused
; PACKEDNODBG: warning: tsan phase guard refused: config-table static_configs: static_configs has a literal struct type and no debug info to tell whether it is a table
; ENDSLOT: warning: tsan phase guard refused: startup helper h reads memory that is not its own

;--- cfg.spec
exclude-writes srv.cpulist @8:8
config-table static_configs @16

;--- ls.spec
lock-scoped jobs mx

;--- packed.spec
exclude-writes srv.cpulist @8:8
config-table static_configs config

;--- aff.spec
startup-helper h

;--- select.ll
; entry = { ptr name, i64 flags, ptr config }; config (offset 16) holds
; &srv.cpulist. The member pointer is read through a select of the field
; address and another slot, and kept in a global.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@spare = internal global ptr null, align 8
@leaked = global ptr null, align 8
define void @remember(ptr %c, i1 %use_spare) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %c, i64 16
  %slot = select i1 %use_spare, ptr @spare, ptr %f
  %mp = load ptr, ptr %slot, align 8
  store ptr %mp, ptr @leaked, align 8
  ret void
}

;--- copy.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@saved = global %struct.entry zeroinitializer, align 8
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
define void @save(ptr %c) sanitize_thread {
  call void @llvm.memcpy.p0.p0.i64(ptr @saved, ptr %c, i64 24, i1 false)
  ret void
}

;--- intload.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define i64 @peek(ptr %c) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %c, i64 16
  %v = load i64, ptr %f, align 8
  ret i64 %v
}

;--- constaddr.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
@fieldp = global ptr null, align 8
define void @publish() sanitize_thread {
  store ptr getelementptr inbounds (i8, ptr @static_configs, i64 16), ptr @fieldp, align 8
  ret void
}

;--- vararg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }], align 8
define internal void @vlog(i32 %n, ...) sanitize_thread {
  ret void
}
define void @logit(ptr %c) sanitize_thread {
  %f = getelementptr inbounds i8, ptr %c, i64 16
  %mp = load ptr, ptr %f, align 8
  call void (i32, ...) @vlog(i32 1, ptr %mp)
  ret void
}

;--- otherfield.ll
; The member's address sits in the entry's name field, not the named one.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
%struct.entry = type { ptr, i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global [1 x %struct.entry] [%struct.entry { ptr getelementptr inbounds (i8, ptr @srv, i64 8), i64 0, ptr null }], align 8

;--- xchg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
define ptr @swap_out() sanitize_thread {
  %old = atomicrmw xchg ptr @jobs, ptr null seq_cst, align 8
  ret ptr %old
}

;--- cmpxchg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
define i1 @swap_in(ptr %l) sanitize_thread {
  %r = cmpxchg ptr @jobs, ptr null, ptr %l seq_cst seq_cst, align 8
  %ok = extractvalue { ptr, i1 } %r, 1
  ret i1 %ok
}

;--- section.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@jobs = internal global [2 x ptr] zeroinitializer, section "jobs", align 8
@mx = internal global [2 x [40 x i8]] zeroinitializer, align 16
define void @reset() sanitize_thread {
  store ptr null, ptr @jobs, align 8
  ret void
}

;--- endslot.ll
; strtoul's end slot gets an integer: the later read through it is not the
; argument's.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@shared = global [8 x i8] zeroinitializer, align 1
declare i64 @strtoul(ptr, ptr, i32) nounwind
define void @h(ptr %s) sanitize_thread {
  %end = alloca ptr, align 8
  %n = call i64 @strtoul(ptr %s, ptr %end, i32 10)
  store i64 ptrtoint (ptr @shared to i64), ptr %end, align 8
  %e = load ptr, ptr %end, align 8
  %c = load i8, ptr %e, align 1
  ret void
}

;--- packed-leak.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global <{ { ptr, i64, ptr }, { ptr, i64, ptr } }> <{ { ptr, i64, ptr } { ptr null, i64 0, ptr null }, { ptr, i64, ptr } { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) } }>, align 8, !dbg !0
@leaked = global ptr null, align 8
define void @leak(i64 %i) sanitize_thread {
  %e = getelementptr inbounds { ptr, i64, ptr }, ptr @static_configs, i64 %i
  %f = getelementptr inbounds i8, ptr %e, i64 16
  %mp = load ptr, ptr %f, align 8
  store ptr %mp, ptr @leaked, align 8
  ret void
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!10, !11}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "static_configs", scope: !2, file: !3, line: 1, type: !4, isLocal: false, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "t", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !12)
!3 = !DIFile(filename: "t.c", directory: "/")
!4 = !DICompositeType(tag: DW_TAG_array_type, baseType: !5, size: 384, elements: !13)
!5 = !DICompositeType(tag: DW_TAG_structure_type, name: "entry", file: !3, line: 1, size: 192, elements: !6)
!6 = !{!7, !8, !9}
!7 = !DIDerivedType(tag: DW_TAG_member, name: "name", scope: !5, file: !3, line: 1, baseType: !14, size: 64)
!8 = !DIDerivedType(tag: DW_TAG_member, name: "flags", scope: !5, file: !3, line: 1, baseType: !15, size: 64, offset: 64)
!9 = !DIDerivedType(tag: DW_TAG_member, name: "config", scope: !5, file: !3, line: 1, baseType: !14, size: 64, offset: 128)
!10 = !{i32 7, !"Dwarf Version", i32 5}
!11 = !{i32 2, !"Debug Info Version", i32 3}
!12 = !{!0}
!13 = !{!16}
!14 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!15 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!16 = !DISubrange(count: 2)

;--- packed-ok.ll
; The twin: the member pointer is only dereferenced.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global <{ { ptr, i64, ptr }, { ptr, i64, ptr } }> <{ { ptr, i64, ptr } { ptr null, i64 0, ptr null }, { ptr, i64, ptr } { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) } }>, align 8, !dbg !0
define ptr @peek(i64 %i) sanitize_thread {
  %e = getelementptr inbounds { ptr, i64, ptr }, ptr @static_configs, i64 %i
  %f = getelementptr inbounds i8, ptr %e, i64 16
  %mp = load ptr, ptr %f, align 8
  %s = load ptr, ptr %mp, align 8
  ret ptr %s
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!10, !11}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "static_configs", scope: !2, file: !3, line: 1, type: !4, isLocal: false, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "t", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !12)
!3 = !DIFile(filename: "t.c", directory: "/")
!4 = !DICompositeType(tag: DW_TAG_array_type, baseType: !5, size: 384, elements: !13)
!5 = !DICompositeType(tag: DW_TAG_structure_type, name: "entry", file: !3, line: 1, size: 192, elements: !6)
!6 = !{!7, !8, !9}
!7 = !DIDerivedType(tag: DW_TAG_member, name: "name", scope: !5, file: !3, line: 1, baseType: !14, size: 64)
!8 = !DIDerivedType(tag: DW_TAG_member, name: "flags", scope: !5, file: !3, line: 1, baseType: !15, size: 64, offset: 64)
!9 = !DIDerivedType(tag: DW_TAG_member, name: "config", scope: !5, file: !3, line: 1, baseType: !14, size: 64, offset: 128)
!10 = !{i32 7, !"Dwarf Version", i32 5}
!11 = !{i32 2, !"Debug Info Version", i32 3}
!12 = !{!0}
!13 = !{!16}
!14 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!15 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!16 = !DISubrange(count: 2)

;--- packed-nodbg.ll
; packed-ok.ll without its debug info.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
@static_configs = global <{ { ptr, i64, ptr }, { ptr, i64, ptr } }> <{ { ptr, i64, ptr } { ptr null, i64 0, ptr null }, { ptr, i64, ptr } { ptr null, i64 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) } }>, align 8
define ptr @peek(i64 %i) sanitize_thread {
  %e = getelementptr inbounds { ptr, i64, ptr }, ptr @static_configs, i64 %i
  %f = getelementptr inbounds i8, ptr %e, i64 16
  %mp = load ptr, ptr %f, align 8
  %s = load ptr, ptr %mp, align 8
  ret ptr %s
}
