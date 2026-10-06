; -tsan-fe-sink: __tsan_func_entry before the first event point on each path (a call, or an inline test's miss call),
; __tsan_func_exit only where the entry happened (a flag, promoted to a phi). A miss call that may come first enters by
; itself: *_miss2_fe gets the return address unless the flag says the frame is there.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-fe-sink -S | FileCheck %s
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-fe-sink -tsan-inline-func-entry-exit -S | FileCheck %s --check-prefix=INL

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

declare void @ext() nounwind
declare void @may_throw()
declare i32 @__gxx_personality_v0(...)

; A leaf: the only runtime call is the miss call, which enters by itself; the exit before the return runs only if the
; flag says the entry happened.
; CHECK-LABEL: define i32 @leaf(
; CHECK:       entry:
; CHECK:         [[RA:%[^ ]+]] = call ptr @llvm.returnaddress(i32 0)
; CHECK-NOT:     call void @__tsan_func_entry
; CHECK:         %tsan.entry.pc = select i1 {{.*}}, ptr null, ptr [[RA]]
; CHECK-NEXT:    call void @__tsan_read4_miss2_fe(ptr {{.*}}, ptr {{.*}}, ptr {{.*}}, i32 {{.*}}, ptr %tsan.entry.pc)
; CHECK:         phi i1
; CHECK:         call void @__tsan_func_exit()
; CHECK:         ret i32
define i32 @leaf(ptr %p) sanitize_thread {
entry:
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

; Sinkable: the call on one branch is an event point and gets the entry in front of it under the flag's test; the
; store's miss call enters by itself.
; CHECK-LABEL: define void @sinkable(
; CHECK:       entry:
; CHECK-NOT:     call void @__tsan_func_entry
; CHECK:         call void @__tsan_write4_miss2_fe(
; CHECK:       call:
; CHECK:         call void @__tsan_func_entry(ptr
; CHECK:         call void @ext()
; CHECK:         phi i1
; CHECK:         call void @__tsan_func_exit()
; CHECK:         ret void
define void @sinkable(ptr %p, i1 %c) sanitize_thread {
entry:
  store i32 1, ptr %p, align 4
  br i1 %c, label %call, label %done
call:
  call void @ext()
  br label %done
done:
  ret void
}

; A miss after a call: every path has entered, so the plain miss call.
; CHECK-LABEL: define void @after_call(
; CHECK:         call void @__tsan_func_entry(ptr
; CHECK:         call void @ext()
; CHECK-NOT:     _miss2_fe
; CHECK:         call void @__tsan_write4_miss2(
; CHECK:         ret void
define void @after_call(ptr %p) sanitize_thread {
entry:
  br label %body
body:
  call void @ext()
  store i32 1, ptr %p, align 4
  ret void
}

; A call in the entry block: the entry stays at the top, the exit unconditional.
; CHECK-LABEL: define void @entry_report(
; CHECK:       entry:
; CHECK-NEXT:    call ptr @llvm.returnaddress(i32 0)
; CHECK-NEXT:    call void @__tsan_func_entry(ptr
; CHECK:         call void @ext()
; CHECK-NOT:     phi i1
; CHECK:         call void @__tsan_func_exit()
; CHECK-NEXT:    ret void
define void @entry_report(ptr %p) sanitize_thread {
entry:
  call void @ext()
  store i32 1, ptr %p, align 4
  ret void
}

; A call that may unwind, on one branch: EscapeEnumerator's cleanup exits only if the entry happened.
; CHECK-LABEL: define void @cleanup(
; CHECK:         call void @__tsan_func_entry(ptr
; CHECK:         invoke void @may_throw()
; CHECK:         landingpad
; CHECK:         br i1
; CHECK:         call void @__tsan_func_exit()
; CHECK:         resume
define void @cleanup(i1 %c) sanitize_thread personality ptr @__gxx_personality_v0 {
entry:
  br i1 %c, label %call, label %done
call:
  call void @may_throw()
  br label %done
done:
  ret void
}

; With -tsan-inline-func-entry-exit a sunk entry in front of a call is the inline sequence; a miss call still enters by
; itself, in the runtime, and only the exit is inline.
; INL-LABEL: define i32 @leaf(
; INL-NOT:     store atomic volatile i64 %tsan.tpos.next
; INL:         call void @__tsan_read4_miss2_fe(
; INL:         store atomic volatile i64 %tsan.tpos.next{{[0-9]*}},
; INL:         ret i32
; INL-LABEL: define void @sinkable(
; INL:       call:
; INL:         store atomic volatile i64 %tsan.tpos.next{{[0-9]*}},
; INL:         call void @ext()
