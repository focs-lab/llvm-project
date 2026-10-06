; -tsan-inline-hot-list: the inline hit test (-tsan-inline-hit-test) only at
; the listed source locations, and the inline entry and exit
; (-tsan-inline-func-entry-exit) only in functions holding one. A listed path
; is a suffix of the location's directory and file that starts at a '/'.
; Without the list every access and function gets the inline code.

; RUN: rm -rf %t && mkdir %t
; RUN: echo '# training run' > %t/hot.txt
; RUN: echo 'dir/a.c:3:5' >> %t/hot.txt
; RUN: echo 'ir/a.c:4:5' >> %t/hot.txt
; RUN: echo 'dir/a.c:9:7' >> %t/hot.txt
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-func-entry-exit -tsan-inline-hot-list=%t/hot.txt -S | FileCheck %s --check-prefix=HOT
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-func-entry-exit -S | FileCheck %s --check-prefix=ALL
; With -tsan-inline-hot-list-scope=hit-test the list places the hit test alone:
; every function keeps its inline entry and exit.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-func-entry-exit -tsan-inline-hot-list=%t/hot.txt -tsan-inline-hot-list-scope=hit-test -S | FileCheck %s --check-prefix=SCOPE
; RUN: echo 'a.c:3' > %t/bad.txt
; RUN: not opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hot-list=%t/bad.txt -S 2>&1 | FileCheck %s --check-prefix=BAD
; RUN: not opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hot-list=%t/none.txt -S 2>&1 | FileCheck %s --check-prefix=NONE

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4
@h = global i32 0, align 4

; Line 3 is listed: its test is inline. Line 4 is listed only as ir/a.c, which
; ends dir/a.c's path but not at a '/': it keeps the call. The function holds
; a listed location, so its entry is inline.
; HOT-LABEL: @hot(
; HOT-NOT:   call void @__tsan_func_entry(
; HOT:       %tsan.tpos
; HOT:       call void @__tsan_write4_miss2(ptr {{.*}}, ptr @g,
; HOT:       call void @__tsan_write4(ptr @h)
; ALL-LABEL: @hot(
; ALL:       %tsan.tpos
; ALL:       call void @__tsan_write4_miss2(ptr {{.*}}, ptr @g,
; ALL:       call void @__tsan_write4_miss2(ptr {{.*}}, ptr @h,
define void @hot() sanitize_thread !dbg !10 {
  store i32 1, ptr @g, align 4, !dbg !11
  store i32 2, ptr @h, align 4, !dbg !12
  ret void, !dbg !13
}

; Nothing listed: the call at the entry and at the access.
; HOT-LABEL: @cold(
; HOT-NOT:   %tsan.tpos
; HOT:       call void @__tsan_func_entry(
; HOT-NOT:   %tsan.tpos
; HOT:       call void @__tsan_write4(ptr @g)
; HOT-NOT:   %tsan.tpos
; HOT:       call void @__tsan_func_exit(
; ALL-LABEL: @cold(
; ALL:       %tsan.tpos
; ALL:       call void @__tsan_write4_miss2(ptr {{.*}}, ptr @g,
; SCOPE-LABEL: @cold(
; SCOPE:     %tsan.tpos
; SCOPE:     call void @__tsan_write4(ptr @g)
define void @cold() sanitize_thread !dbg !20 {
  store i32 3, ptr @g, align 4, !dbg !21
  ret void, !dbg !22
}

; The listed location 9:7 lies in a function inlined here: the access and the
; entry of the function it now sits in are inline.
; HOT-LABEL: @caller(
; HOT:       %tsan.tpos
; HOT:       call void @__tsan_write4_miss2(ptr {{.*}}, ptr @h,
define void @caller() sanitize_thread !dbg !30 {
  store i32 4, ptr @h, align 4, !dbg !32
  ret void, !dbg !33
}

; No location: never listed.
; HOT-LABEL: @nodbg(
; HOT:       call void @__tsan_func_entry(
; HOT:       call void @__tsan_write4(ptr @g)
; SCOPE-LABEL: @nodbg(
; SCOPE:     %tsan.tpos
; SCOPE:     call void @__tsan_write4(ptr @g)
define void @nodbg() sanitize_thread {
  store i32 5, ptr @g, align 4
  ret void
}

; BAD: -tsan-inline-hot-list: bad line: a.c:3
; NONE: -tsan-inline-hot-list: cannot read

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "/x/dir")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DISubroutineType(types: !{})
!10 = distinct !DISubprogram(name: "hot", scope: !1, file: !1, line: 2, type: !3, unit: !0)
!11 = !DILocation(line: 3, column: 5, scope: !10)
!12 = !DILocation(line: 4, column: 5, scope: !10)
!13 = !DILocation(line: 5, column: 1, scope: !10)
!20 = distinct !DISubprogram(name: "cold", scope: !1, file: !1, line: 7, type: !3, unit: !0)
!21 = !DILocation(line: 8, column: 5, scope: !20)
!22 = !DILocation(line: 8, column: 9, scope: !20)
!30 = distinct !DISubprogram(name: "caller", scope: !1, file: !1, line: 12, type: !3, unit: !0)
!31 = distinct !DISubprogram(name: "callee", scope: !1, file: !1, line: 9, type: !3, unit: !0)
!32 = !DILocation(line: 9, column: 7, scope: !31, inlinedAt: !34)
!33 = !DILocation(line: 13, column: 1, scope: !30)
!34 = !DILocation(line: 13, column: 3, scope: !30)
