; Phase guard, frozen pointees. A spec that names one is refused (A48b L1):
; the frozen rule does not follow selects, copies or returns, and the range
; skip cannot keep a pointee checked. The write checks of A47a M2b still run
; and name their write (a memory intrinsic into the pointee, free of it); the
; twin without the frozen line is accepted.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/reads.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/frozen.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=READS
; RUN: opt < %t/reads.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/plain.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=PLAIN --allow-empty
; RUN: opt < %t/copy-into.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/frozen.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=COPYINTO
; RUN: opt < %t/fill.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/frozen.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=FILL
; RUN: opt < %t/free.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/frozen.spec -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=FREE

; READS: warning: tsan phase guard refused: the spec names frozen pointees, which the guard does not accept
; PLAIN-NOT: phase guard refused
; COPYINTO: warning: tsan phase guard refused: set_name writes through a frozen pointer with llvm.memcpy
; FILL: warning: tsan phase guard refused: clear_name writes through a frozen pointer with llvm.memset
; FREE: warning: tsan phase guard refused: drop_name passes a frozen pointer to free

;--- frozen.spec
frozen srv.name @8:8

;--- plain.spec
exclude-writes srv.name @8:8

;--- reads.ll
; srv = { i64, ptr name }: name's pointee is frozen. Copying from it and
; measuring it read it only.
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
declare i64 @strlen(ptr nocapture) nounwind
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
define i64 @copy_name(ptr %dst) sanitize_thread {
  %n = load ptr, ptr getelementptr inbounds (i8, ptr @srv, i64 8), align 8
  call void @llvm.memcpy.p0.p0.i64(ptr %dst, ptr %n, i64 8, i1 false)
  %l = call i64 @strlen(ptr %n)
  ret i64 %l
}

;--- copy-into.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
define void @set_name(ptr %src) sanitize_thread {
  %n = load ptr, ptr getelementptr inbounds (i8, ptr @srv, i64 8), align 8
  call void @llvm.memcpy.p0.p0.i64(ptr %n, ptr %src, i64 8, i1 false)
  ret void
}

;--- fill.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
define void @clear_name() sanitize_thread {
  %n = load ptr, ptr getelementptr inbounds (i8, ptr @srv, i64 8), align 8
  call void @llvm.memset.p0.i64(ptr %n, i8 0, i64 8, i1 false)
  ret void
}

;--- free.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.srv = type { i64, ptr }
@srv = external global %struct.srv, align 8
declare void @free(ptr) nounwind
define void @drop_name() sanitize_thread {
  %n = load ptr, ptr getelementptr inbounds (i8, ptr @srv, i64 8), align 8
  call void @free(ptr %n)
  ret void
}
