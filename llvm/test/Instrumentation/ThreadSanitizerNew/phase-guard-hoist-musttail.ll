; Phase guard, -tsan-phase-hoist-front: the single bit is read again after
; each call, but not after a musttail call, which only a return may follow (the
; verifier rejects anything between them, and nothing after the call reads the
; bit). A plain call still gets its read. Before the fix the pass inserted the
; read after the musttail call and the module failed to verify (protobuf's
; TcParser::MiniParse in MySQL).

; RUN: echo 'exclude-all nothing_here' > %t.spec
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t.spec -tsan-phase-hoist-front -S | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare ptr @callee(ptr, ptr)

; CHECK-LABEL: define ptr @tail(
; CHECK:         %r = musttail call ptr @callee(ptr %p, ptr %q)
; CHECK-NEXT:    ret ptr %r
; CHECK:         {{%r2[0-9]*}} = {{call|invoke}} ptr @callee(ptr %p, ptr %q)
; CHECK:         %tsan.single.h{{[0-9]*}} = and i32
; CHECK:         ret ptr
define ptr @tail(ptr %p, ptr %q) sanitize_thread {
entry:
  %v = load i32, ptr %p
  %c = icmp eq i32 %v, 0
  br i1 %c, label %a, label %b
a:
  store i32 2, ptr %q
  %r = musttail call ptr @callee(ptr %p, ptr %q)
  ret ptr %r
b:
  store i32 1, ptr %q
  %r2 = call ptr @callee(ptr %p, ptr %q)
  %w = load i32, ptr %q
  ret ptr %r2
}
