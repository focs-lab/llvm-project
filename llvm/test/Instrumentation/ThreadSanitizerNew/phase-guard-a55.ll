; Phase guard: the compiler findings of audit A55.
; - L1 - a whole exclusion covers each element's padding: A is
;   [2 x x86_fp80] (copies 16 bytes apart, 10 stored), and a byte store at
;   12 keeps its check in front of the skip (noskip); the same store to an
;   unlisted B stays skippable.
; - A member whose offset and size wrap past 2^64 refuses (the sum would land
;   below 2^62 and pass).
; - A member path on a weak definition without @OFFSET:SIZE says why it
;   refuses: the definition may be replaced at link time.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/pad.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/pad.spec -S 2>&1 | FileCheck %s --check-prefix=PAD --implicit-check-not='phase guard refused'
; RUN: opt < %t/wrap.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/wrap.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=WRAP
; RUN: opt < %t/weakpath.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/weakpath.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=WEAKPATH

; PAD-LABEL: define void @pad(
; PAD:         %tsan.fs.noskip{{[0-9]*}} = and i32
; PAD:         store i8 0, ptr getelementptr inbounds (i8, ptr @A, i64 12)
; PAD-LABEL: define void @pad_twin(
; PAD:         tsan.single{{[0-9]*}} = and i32
; PAD:         store i8 0, ptr getelementptr inbounds (i8, ptr @B, i64 12)

; WRAP: warning: tsan phase guard refused: X.f at @18446744073709551608:16 is empty or ends above 2^62

; WEAKPATH: warning: tsan phase guard refused: W may be replaced at link time, so .f needs @OFFSET:SIZE

;--- pad.spec
exclude-all A

;--- pad.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@A = global [2 x x86_fp80] zeroinitializer, align 16
@B = global [2 x x86_fp80] zeroinitializer, align 16
define void @pad() sanitize_thread {
  store i8 0, ptr getelementptr inbounds (i8, ptr @A, i64 12), align 1
  ret void
}
define void @pad_twin() sanitize_thread {
  store i8 0, ptr getelementptr inbounds (i8, ptr @B, i64 12), align 1
  ret void
}

;--- wrap.spec
exclude-writes X.f @18446744073709551608:16

;--- wrap.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.T = type { i64, ptr }
@X = global %struct.T zeroinitializer, align 8
define void @f() sanitize_thread {
  store i64 0, ptr @X, align 8
  ret void
}

;--- weakpath.spec
exclude-writes W.f

;--- weakpath.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.T = type { i64, ptr }
@W = weak global %struct.T zeroinitializer, align 8
define void @f() sanitize_thread {
  store i64 0, ptr @W, align 8
  ret void
}
