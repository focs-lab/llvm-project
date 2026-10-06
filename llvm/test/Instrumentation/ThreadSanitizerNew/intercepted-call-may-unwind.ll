; The interceptor toggle around strlen/strcmp/memchr on a provably local buffer
; raises the running state's ignore_interceptors count before the call and
; lowers it in the instruction after. If the call can unwind, the instruction
; after is never reached and the thread runs the rest of the program with
; interceptors off: every later intercepted access is lost. So the toggle is
; emitted only for a call that cannot unwind (nounwind on the call or the
; callee).

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-toggle-without-summary -S | FileCheck %s

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64-S128"

declare i64 @strlen(ptr)
declare i64 @strlen_nounwind(ptr) nounwind

; CHECK-LABEL: @may_unwind
; CHECK-NOT: %tsan.interceptors.off{{[0-9]*}} = add i32
; CHECK: {{call|invoke}} i64 @strlen(
; CHECK-NOT: %tsan.interceptors.{{on|off}}
; CHECK: ret i64
define i64 @may_unwind() sanitize_thread {
  %b = alloca [8 x i8], align 1
  store i8 0, ptr %b, align 1
  %n = call i64 @strlen(ptr %b)
  ret i64 %n
}

; The count is the running state's: placeholder->current (byte 40), then
; byte 8 of that state.
; CHECK-LABEL: @call_nounwind
; CHECK: %[[TP:.*]] = call ptr @llvm.threadlocal.address.p0(ptr @__tsan_thread_placeholder)
; CHECK: %[[CP:.*]] = getelementptr inbounds i8, ptr %[[TP]], i64 40
; CHECK: %[[THR:tsan.thr[0-9]*]] = load ptr, ptr %[[CP]]
; CHECK: %[[CNT:tsan.ignore.interceptors[0-9]*]] = getelementptr i8, ptr %[[THR]], i64 8
; CHECK: %tsan.interceptors.off{{[0-9]*}} = add i32
; CHECK: call i64 @strlen(
; CHECK: %tsan.interceptors.on{{[0-9]*}} = sub i32
; CHECK: ret i64
define i64 @call_nounwind() sanitize_thread {
  %b = alloca [8 x i8], align 1
  store i8 0, ptr %b, align 1
  %n = call i64 @strlen(ptr %b) nounwind
  ret i64 %n
}
