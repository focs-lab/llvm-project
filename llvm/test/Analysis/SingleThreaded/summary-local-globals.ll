; -tsan-summary-local-globals: read-only statics travel in the whole-program
; summary, keyed by their compile unit's identity (file name as given and the
; MD5 of its contents, from the debug info) and source name (a static inside a
; function qualified by the function, however deep its block), so that the
; unit that defines them, compiled alone, takes the verdict. The summary lists
; the linked units; a unit takes statics only if it is listed exactly once
; (audit A37d, D1).
; - b.c's @locks and init_b's static count are written by init_b, which main
;   calls before any thread starts, and read by worker_b: read-only in the
;   whole program, not in b.c alone. @nodbg (no debug entry) and @two (two)
;   have no key and are not carried.
; - p.c and q.c each have a static s. p.c's is written before any thread
;   starts; q.c's is written by its thread. Only p.c's is carried, and q.c,
;   compiled alone with the summary, does not take its own s.
; - Two units named dup.c each have a static x, both read-only, and two named
;   dup2.c a static y, one read-only and one written by a thread: their keys
;   collide, and none of them is carried.
; - n.c has a file-scope static x and a static x in a block of fnb: two keys.
; - d.c's static r is written after a logger thread starts, which never reads
;   it, and before its reader starts: read-only only under the thread-root
;   rule (-tsan-swmr-thread-roots), and carried only then.
; - Readers that take nothing: util.c with another MD5, a unit outside the link
;   with a linked unit's file name (D1); dupid.c, listed twice; b.c recompiled
;   with an ignore-sync region (the unit concludes nothing); b.c whose own scan
;   sees @locks escape to an external function (D2).
; - The TSan pass on b.c with the summary drops worker_b's check of @locks.
; Every static a reader is checked on is written by a function main calls
; before any thread starts, so it is read-only only through the summary: a
; reader that takes nothing shows it as written.
; Without the flag, on either side, nothing local is carried or taken.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: llvm-link -S %t/a.ll %t/b.ll %t/c1.ll %t/c2.ll %t/p.ll %t/q.ll %t/e1.ll %t/e2.ll %t/d.ll %t/n.ll %t/u1.ll %t/i1.ll %t/i2.ll -o %t/linked.ll
; RUN: opt < %t/linked.ll -passes='require<single-threaded>' -disable-output \
; RUN:   -tsan-use-analysis-summaries -tsan-whole-program \
; RUN:   -tsan-external-symbols=%S/Inputs/no-external-symbols.txt \
; RUN:   -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -tsan-summary-local-globals
; RUN: FileCheck %s --check-prefix=FILE --implicit-check-not=dup.c --implicit-check-not=dup2.c --implicit-check-not='local q.c' --implicit-check-not='local d.c' --implicit-check-not=nodbg --implicit-check-not=' two' < %t/sum/st_summary.txt
; RUN: opt < %t/linked.ll -passes='require<single-threaded>' -disable-output \
; RUN:   -tsan-use-analysis-summaries -tsan-whole-program -tsan-swmr-thread-roots \
; RUN:   -tsan-external-symbols=%S/Inputs/no-external-symbols.txt \
; RUN:   -tsan-summary-dir=%t/sumr -tsan-summary-id=t1 -tsan-summary-local-globals
; RUN: FileCheck %s --check-prefixes=FILE,FILE-RULE --implicit-check-not=dup.c --implicit-check-not=dup2.c --implicit-check-not='local q.c' < %t/sumr/st_summary.txt
; RUN: opt < %t/linked.ll -passes='require<single-threaded>' -disable-output \
; RUN:   -tsan-use-analysis-summaries -tsan-whole-program \
; RUN:   -tsan-external-symbols=%S/Inputs/no-external-symbols.txt \
; RUN:   -tsan-summary-dir=%t/sum0 -tsan-summary-id=t1
; RUN: FileCheck %s --check-prefix=FILE0 < %t/sum0/st_summary.txt
; DEFINE: %{read} = -passes='print<single-threaded>' -disable-output -tsan-use-analysis-summaries -tsan-summary-id=t1
; RUN: opt < %t/b.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=SEEDED
; RUN: opt < %t/b.ll %{read} -tsan-summary-dir=%t/sum 2>&1 | FileCheck %s --check-prefix=NOFLAG
; RUN: opt < %t/q.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=QUNIT
; RUN: opt < %t/p.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=PUNIT
; RUN: opt < %t/n.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=NUNIT
; RUN: opt < %t/d.ll %{read} -tsan-summary-dir=%t/sumr -tsan-swmr-thread-roots -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=DUNIT
; RUN: opt < %t/u1.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=UTIL
; RUN: opt < %t/u2.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=NOTUTIL
; RUN: opt < %t/i1.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=DUPID
; RUN: opt < %t/bign.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=NOFLAG
; RUN: opt < %t/besc.ll %{read} -tsan-summary-dir=%t/sum -tsan-summary-local-globals 2>&1 | FileCheck %s --check-prefix=NOFLAG
; RUN: opt < %t/b.ll -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -tsan-use-swmr -tsan-use-analysis-summaries -tsan-summary-id=t1 -tsan-summary-dir=%t/sum -tsan-summary-local-globals -S | FileCheck %s --check-prefix=PASS
; RUN: opt < %t/b.ll -passes='module(tsan-module),function(tsan)' -tsan-use-single-threaded -tsan-use-swmr -tsan-use-analysis-summaries -tsan-summary-id=t1 -tsan-summary-dir=%t/sum -S | FileCheck %s --check-prefix=PASS0

; FILE: # tsan-summary-flags: {{.*}} summary-local-globals=1
; FILE: # tsan-summary-link: <stdin>
; FILE: --- Read-Only Global Variables
; FILE-DAG: {{^}}local b.c 0000000000000000000000000000000b init_b::count{{$}}
; FILE-DAG: {{^}}local b.c 0000000000000000000000000000000b locks{{$}}
; FILE-DAG: {{^}}local p.c 000000000000000000000000000000a1 s{{$}}
; FILE-DAG: {{^}}local n.c 000000000000000000000000000000a5 x{{$}}
; FILE-DAG: {{^}}local n.c 000000000000000000000000000000a5 fnb::x{{$}}
; FILE-DAG: {{^}}local util.c 000000000000000000000000000000f1 k{{$}}
; FILE-RULE-DAG: {{^}}local d.c 000000000000000000000000000000a4 r{{$}}
; FILE: --- Linked Units (file MD5) ---
; FILE-DAG: {{^}}b.c 0000000000000000000000000000000b{{$}}
; FILE-DAG: {{^}}dupid.c 000000000000000000000000000000d1{{$}}
; FILE0: --- Read-Only Global Variables
; FILE0-NOT: local
; FILE0-NOT: Linked Units
; SEEDED-LABEL: Read-Only Globals
; SEEDED-DAG: {{^}}  locks{{$}}
; SEEDED-DAG: {{^}}  init_b.count{{$}}
; NOFLAG-LABEL: Read-Only Globals
; NOFLAG-NOT: {{^}}  locks{{$}}
; NOFLAG-NOT: {{^}}  init_b.count{{$}}
; QUNIT-LABEL: Read-Only Globals
; QUNIT-NOT: {{^}}  s{{$}}
; PUNIT-LABEL: Read-Only Globals
; PUNIT: {{^}}  s{{$}}
; NUNIT-LABEL: Read-Only Globals
; NUNIT-DAG: {{^}}  x{{$}}
; NUNIT-DAG: {{^}}  fnb.x{{$}}
; DUNIT-LABEL: Read-Only Globals
; DUNIT: {{^}}  r{{$}}
; UTIL-LABEL: Read-Only Globals
; UTIL: {{^}}  k{{$}}
; NOTUTIL-LABEL: Read-Only Globals
; NOTUTIL-NOT: {{^}}  k{{$}}
; DUPID-LABEL: Read-Only Globals
; DUPID-NOT: {{^}}  z{{$}}
; PASS-LABEL: define ptr @worker_b(
; PASS-NOT: call void @__tsan_read4(ptr @locks)
; PASS: ret ptr null
; PASS0-LABEL: define ptr @worker_b(
; PASS0: call void @__tsan_read4(ptr @locks)

;--- a.ll
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @init_b()
declare ptr @worker_b(ptr)
declare void @init_p()
declare ptr @worker_p(ptr)
declare ptr @worker_q(ptr)
declare ptr @worker_y(ptr)
declare ptr @logger_d(ptr)
declare void @init_d()
declare ptr @reader_d(ptr)
declare ptr @worker_n(ptr)
declare ptr @worker_u(ptr)
declare ptr @worker_i1(ptr)
declare ptr @worker_i2(ptr)
declare void @init_n()
declare void @init_u()
declare void @init_i1()
declare void @init_i2()
define i32 @main() {
  %t = alloca i64
  call void @init_b()
  call void @init_p()
  call void @init_n()
  call void @init_u()
  call void @init_i1()
  call void @init_i2()
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @worker_b, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @worker_p, ptr null)
  %c3 = call i32 @pthread_create(ptr %t, ptr null, ptr @worker_q, ptr null)
  %c4 = call i32 @pthread_create(ptr %t, ptr null, ptr @worker_y, ptr null)
  %c7 = call i32 @pthread_create(ptr %t, ptr null, ptr @worker_n, ptr null)
  %c8 = call i32 @pthread_create(ptr %t, ptr null, ptr @worker_u, ptr null)
  %c9 = call i32 @pthread_create(ptr %t, ptr null, ptr @worker_i1, ptr null)
  %c10 = call i32 @pthread_create(ptr %t, ptr null, ptr @worker_i2, ptr null)
  %c5 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger_d, ptr null)
  call void @init_d()
  %c6 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader_d, ptr null)
  ret i32 0
}

;--- b.ll
@locks = internal global i32 0, align 4, !dbg !0
@init_b.count = internal global i32 0, align 4, !dbg !5
@nodbg = internal global i32 0, align 4
@two = internal global i32 0, align 4, !dbg !12, !dbg !14
define void @init_b() !dbg !7 {
  store i32 1, ptr @locks, align 4
  store i32 2, ptr @init_b.count, align 4
  store i32 3, ptr @nodbg, align 4
  store i32 4, ptr @two, align 4
  ret void
}
define ptr @worker_b(ptr %a) sanitize_thread {
  %v = load i32, ptr @locks, align 4
  %w = load i32, ptr @init_b.count, align 4
  %x = load i32, ptr @nodbg, align 4
  %y = load i32, ptr @two, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!10}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "locks", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !9)
!3 = !DIFile(filename: "b.c", directory: "/src", checksumkind: CSK_MD5, checksum: "0000000000000000000000000000000b")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !DIGlobalVariableExpression(var: !6, expr: !DIExpression())
!6 = distinct !DIGlobalVariable(name: "count", scope: !7, file: !3, line: 3, type: !4, isLocal: true, isDefinition: true)
!7 = distinct !DISubprogram(name: "init_b", scope: !3, file: !3, line: 2, type: !8, spFlags: DISPFlagDefinition, unit: !2)
!8 = !DISubroutineType(types: !11)
!9 = !{!0, !5, !12, !14}
!10 = !{i32 2, !"Debug Info Version", i32 3}
!11 = !{null}
!12 = !DIGlobalVariableExpression(var: !13, expr: !DIExpression())
!13 = distinct !DIGlobalVariable(name: "two", scope: !2, file: !3, line: 5, type: !4, isLocal: true, isDefinition: true)
!14 = !DIGlobalVariableExpression(var: !15, expr: !DIExpression())
!15 = distinct !DIGlobalVariable(name: "two_alias", scope: !2, file: !3, line: 6, type: !4, isLocal: true, isDefinition: true)

;--- bign.ll
@locks = internal global i32 0, align 4, !dbg !0
declare void @__tsan_ignore_thread_sync_begin()
define void @init_b() {
  call void @__tsan_ignore_thread_sync_begin()
  store i32 1, ptr @locks, align 4
  ret void
}
define ptr @worker_b(ptr %a) {
  %v = load i32, ptr @locks, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "locks", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "b.c", directory: "/build", checksumkind: CSK_MD5, checksum: "0000000000000000000000000000000b")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- besc.ll
@locks = internal global i32 0, align 4, !dbg !0
declare void @ext(ptr)
define void @init_b() {
  store i32 1, ptr @locks, align 4
  call void @ext(ptr @locks)
  ret void
}
define ptr @worker_b(ptr %a) {
  %v = load i32, ptr @locks, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "locks", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "b.c", directory: "/build", checksumkind: CSK_MD5, checksum: "0000000000000000000000000000000b")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- c1.ll
@x = internal global i32 1, align 4, !dbg !0
define i32 @get1() {
  %v = load i32, ptr @x, align 4
  ret i32 %v
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "x", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "dup.c", directory: "/src/one", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000c1")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- c2.ll
@x = internal global i32 2, align 4, !dbg !0
define i32 @get2() {
  %v = load i32, ptr @x, align 4
  ret i32 %v
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "x", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "dup.c", directory: "/src/two", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000c1")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- p.ll
@s = internal global i32 0, align 4, !dbg !0
define void @init_p() {
  store i32 1, ptr @s, align 4
  ret void
}
define ptr @worker_p(ptr %a) {
  %v = load i32, ptr @s, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "s", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "p.c", directory: "/src", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000a1")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- q.ll
@s = internal global i32 0, align 4, !dbg !0
define ptr @worker_q(ptr %a) {
  store i32 1, ptr @s, align 4
  %v = load i32, ptr @s, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "s", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "q.c", directory: "/src", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000a2")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- e1.ll
@y = internal global i32 1, align 4, !dbg !0
define i32 @get3() {
  %v = load i32, ptr @y, align 4
  ret i32 %v
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "y", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "dup2.c", directory: "/src/one", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000e1")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- e2.ll
@y = internal global i32 2, align 4, !dbg !0
define ptr @worker_y(ptr %a) {
  store i32 3, ptr @y, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "y", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "dup2.c", directory: "/src/two", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000e1")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- d.ll
@r = internal global i32 0, align 4, !dbg !0
define ptr @logger_d(ptr %a) {
  ret ptr null
}
define void @init_d() {
  store i32 7, ptr @r, align 4
  ret void
}
define ptr @reader_d(ptr %a) {
  %v = load i32, ptr @r, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "r", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "d.c", directory: "/src", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000a4")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- n.ll
@x = internal global i32 0, align 4, !dbg !0
@fnb.x = internal global i32 0, align 4, !dbg !5
define void @init_n() {
  store i32 1, ptr @x, align 4
  store i32 2, ptr @fnb.x, align 4
  ret void
}
define ptr @worker_n(ptr %a) !dbg !7 {
  %v = load i32, ptr @x, align 4
  %w = load i32, ptr @fnb.x, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!10}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "x", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !9)
!3 = !DIFile(filename: "n.c", directory: "/src", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000a5")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !DIGlobalVariableExpression(var: !6, expr: !DIExpression())
!6 = distinct !DIGlobalVariable(name: "x", scope: !12, file: !3, line: 4, type: !4, isLocal: true, isDefinition: true)
!7 = distinct !DISubprogram(name: "fnb", scope: !3, file: !3, line: 2, type: !8, spFlags: DISPFlagDefinition, unit: !2)
!8 = !DISubroutineType(types: !11)
!9 = !{!0, !5}
!10 = !{i32 2, !"Debug Info Version", i32 3}
!11 = !{null}
!12 = distinct !DILexicalBlock(scope: !7, file: !3, line: 3, column: 5)

;--- u1.ll
@k = internal global i32 3, align 4, !dbg !0
define void @init_u() {
  store i32 4, ptr @k, align 4
  ret void
}
define ptr @worker_u(ptr %a) {
  %v = load i32, ptr @k, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "k", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "util.c", directory: "/src", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000f1")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- u2.ll
@k = internal global i32 3, align 4, !dbg !0
define void @tool_set(i32 %v) {
  store i32 %v, ptr @k, align 4
  ret void
}
define ptr @worker_u(ptr %a) {
  %v = load i32, ptr @k, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "k", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "util.c", directory: "/tools", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000f2")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- i1.ll
@z = internal global i32 3, align 4, !dbg !0
define void @init_i1() {
  store i32 4, ptr @z, align 4
  ret void
}
define ptr @worker_i1(ptr %a) {
  %v = load i32, ptr @z, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "z", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "dupid.c", directory: "/src", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000d1")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}

;--- i2.ll
@w = internal global i32 3, align 4, !dbg !0
define void @init_i2() {
  store i32 4, ptr @w, align 4
  ret void
}
define ptr @worker_i2(ptr %a) {
  %v = load i32, ptr @w, align 4
  ret ptr null
}
!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!5}
!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "w", scope: !2, file: !3, line: 1, type: !4, isLocal: true, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !3, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !6)
!3 = !DIFile(filename: "dupid.c", directory: "/src/again", checksumkind: CSK_MD5, checksum: "000000000000000000000000000000d1")
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{!0}
