; -tsan-evconf-spec under -tsan-whole-program (closed world, A12): an
; externally visible function nothing outside the program names, whose every
; call in the module passes an owner-buffer pointer, gets its argument covered,
; and the verdict goes to evconf_summary.txt for the per-unit compiles.
;   parse      every call passes rbuf: covered in the whole program and, from
;              the summary, in a unit that defines it without its caller and
;              whose source has the checksum the summary line carries
;   parse2     one call passes a global: checked in both
;   listed     named in -tsan-external-symbols (outside code may call it):
;              checked
; A summary written under another spec is ignored with a warning.

; RUN: rm -rf %t && split-file %s %t && mkdir -p %t/sum %t/cwd && cd %t/cwd
; RUN: opt < %t/wp.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sum -tsan-summary-id=e1 -S | FileCheck %s --check-prefix=WP
; RUN: FileCheck %s --check-prefix=SUM < %t/sum/evconf_summary.txt
; The analysis-only pass (for summary generators that do not instrument)
; writes the same summary.
; RUN: rm -rf %t/sum2 && opt < %t/wp.ll -passes=tsan-evconf-summary -tsan-evconf-spec=%t/spec.txt -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sum2 -tsan-summary-id=e1 -disable-output
; RUN: FileCheck %s --check-prefix=SUM < %t/sum2/evconf_summary.txt
; Without debug info neither side has a checksum to compare: the line is
; ignored with a warning (A35c).
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-summary-dir=%t/sum -tsan-summary-id=e1 -S 2>%t/nodbg.txt | FileCheck %s --check-prefix=UNIT
; RUN: FileCheck %s --check-prefix=NOSUMWARN < %t/nodbg.txt
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec2.txt -tsan-summary-dir=%t/sum -tsan-summary-id=e1 -S 2>%t/warn.txt | FileCheck %s --check-prefix=OTHER
; RUN: FileCheck %s --check-prefix=WARN < %t/warn.txt
; A summary line for a function whose source has changed since (another DWARF
; checksum of its file) is ignored with a warning; with the matching checksum
; it is taken (A35c).
; RUN: mkdir -p %t/sum3 %t/sum4
; RUN: sed 's/^parse 0 .*/parse 0 ffffffffffffffffffffffffffffffff/' %t/sum/evconf_summary.txt > %t/sum3/evconf_summary.txt
; RUN: sed 's/^parse 0 .*/parse 0 00112233445566778899aabbccddeeff/' %t/sum/evconf_summary.txt > %t/sum4/evconf_summary.txt
; RUN: opt < %t/unitdbg.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-summary-dir=%t/sum3 -tsan-summary-id=e1 -S 2>%t/stale.txt | FileCheck %s --check-prefix=STALE
; RUN: FileCheck %s --check-prefix=STALEWARN < %t/stale.txt
; RUN: opt < %t/unitdbg.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-summary-dir=%t/sum4 -tsan-summary-id=e1 -S | FileCheck %s --check-prefix=FRESH
; A line from before the checksum column (two fields) is ignored with a
; warning, against the same unit FRESH takes it in.
; RUN: mkdir -p %t/sum5 && sed 's/^parse 0 .*/parse 0/' %t/sum/evconf_summary.txt > %t/sum5/evconf_summary.txt
; RUN: opt < %t/unitdbg.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-summary-dir=%t/sum5 -tsan-summary-id=e1 -S 2>%t/old.txt | FileCheck %s --check-prefix=STALE
; RUN: FileCheck %s --check-prefix=NOSUMWARN < %t/old.txt
; NOSUMWARN:   evconf_summary.txt: parse has no source checksum to check; ignored
; STALE-LABEL: define void @parse(
; STALE-NOT:   __tsan_evconf_latch
; STALE:       call void @__tsan_read1(ptr %cmd)
; STALEWARN:   evconf_summary.txt: parse was summarized from another version of its source; ignored
; FRESH-LABEL: define void @parse(
; FRESH:       __tsan_evconf_latch
; FRESH:       call void @__tsan_read1(ptr %cmd)
; A summary written under another -tsan-summary-id is ignored (A35b).
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-summary-dir=%t/sum -tsan-summary-id=e2 -S 2>/dev/null | FileCheck %s --check-prefix=OTHER

; WP-LABEL: define void @parse(
; WP:       __tsan_evconf_latch
; WP:       call void @__tsan_read1(ptr %cmd)
; WP-LABEL: define void @parse2(
; WP-NOT:   __tsan_evconf_latch
; WP:       call void @__tsan_read1(ptr %cmd)
; WP-LABEL: define void @listed(
; WP-NOT:   __tsan_evconf_latch
; WP:       call void @__tsan_read1(ptr %cmd)

; SUM:      evconf-spec {{[0-9A-F]+}}
; SUM-NEXT: parse 0
; SUM-NOT:  parse2
; SUM-NOT:  listed

; UNIT-LABEL: define void @parse(
; UNIT-NOT:   __tsan_evconf_latch
; UNIT:       call void @__tsan_read1(ptr %cmd)
; UNIT-LABEL: define void @parse2(
; UNIT-NOT:   __tsan_evconf_latch
; UNIT:       call void @__tsan_read1(ptr %cmd)

; OTHER-LABEL: define void @parse(
; OTHER-NOT:   __tsan_evconf_latch
; OTHER:       call void @__tsan_read1(ptr %cmd)
; WARN: evconf_summary.txt was written under another -tsan-evconf-spec; ignored

;--- spec.txt
struct conn
field 168
latch lend_fn

;--- spec2.txt
struct conn
field 176
latch lend_fn

;--- ext.txt
# tsan-external-symbols v1
listed

;--- wp.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@g = global [8 x i8] zeroinitializer

define void @parse(ptr %cmd) noinline sanitize_thread {
  %v = load i8, ptr %cmd, align 1, !tbaa !5
  ret void
}
define void @parse2(ptr %cmd) noinline sanitize_thread {
  %v = load i8, ptr %cmd, align 1, !tbaa !5
  ret void
}
define void @listed(ptr %cmd) noinline sanitize_thread {
  %v = load i8, ptr %cmd, align 1, !tbaa !5
  ret void
}
define void @caller(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  call void @parse(ptr %rb)
  call void @parse2(ptr %rb)
  call void @listed(ptr %rb)
  ret void
}
define void @caller2() sanitize_thread {
  call void @parse2(ptr @g)
  ret void
}
define i32 @main() sanitize_thread {
  call void @caller2()
  ret i32 0
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168}
!4 = !{!3, !2, i64 168}
!5 = !{!1, !1, i64 0}

;--- unit.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

define void @parse(ptr %cmd) sanitize_thread {
  %v = load i8, ptr %cmd, align 1, !tbaa !1
  ret void
}
define void @parse2(ptr %cmd) sanitize_thread {
  %v = load i8, ptr %cmd, align 1, !tbaa !1
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!2, !2, i64 0}
!2 = !{!"omnipotent char", !0, i64 0}

;--- unitdbg.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

define void @parse(ptr %cmd) sanitize_thread !dbg !12 {
  %v = load i8, ptr %cmd, align 1, !tbaa !1
  ret void
}

!llvm.dbg.cu = !{!10}
!llvm.module.flags = !{!13}
!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!2, !2, i64 0}
!2 = !{!"omnipotent char", !0, i64 0}
!10 = distinct !DICompileUnit(language: DW_LANG_C11, file: !11, emissionKind: FullDebug)
!11 = !DIFile(filename: "u.c", directory: "/t", checksumkind: CSK_MD5, checksum: "00112233445566778899aabbccddeeff")
!12 = distinct !DISubprogram(name: "parse", scope: !11, file: !11, unit: !10, spFlags: DISPFlagDefinition)
!13 = !{i32 2, !"Debug Info Version", i32 3}
