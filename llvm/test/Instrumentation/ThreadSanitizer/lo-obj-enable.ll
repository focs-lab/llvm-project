; -tsan-lo-obj-spec: every module compiled with a spec gets a constructor that
; calls __tsan_lo_obj_enable. Until a module calls it, the runtime answers no
; owner test with "held" and skips the lock, unlock and free hooks that keep
; the answers' caches true, so a program built without a spec pays one load
; for each. The constructor itself is not instrumented. Twin: the same module
; without a spec gets no such constructor and no call.
; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/m.ll -passes='module(tsan-module),function(tsan)' \
; RUN:   -tsan-lo-obj-spec=%t/m.spec -S | FileCheck %t/m.ll --check-prefix=SPEC
; RUN: opt < %t/m.ll -passes='module(tsan-module),function(tsan)' -S \
; RUN:   | FileCheck %t/m.ll --check-prefix=NOSPEC

;--- m.spec
lock Owner mu
root Owner owner self

;--- m.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; SPEC: @llvm.global_ctors = {{.*}}ptr @tsan.loobj.ctor
; SPEC: define internal void @tsan.loobj.ctor()
; SPEC-NEXT: call void @__tsan_lo_obj_enable()
; SPEC-NEXT: ret void
; NOSPEC-NOT: tsan.loobj.ctor
; NOSPEC-NOT: __tsan_lo_obj_enable

define void @f() sanitize_thread {
  ret void
}
