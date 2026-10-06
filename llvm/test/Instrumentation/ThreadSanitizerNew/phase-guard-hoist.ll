; Phase guard, -tsan-phase-hoist-front: the single bit (the fast state's bit
; 30) is read at the function's entry and right after each call or atomic
; operation, and every front test branches on the value read last before its
; access (a phi where paths meet); the thread's state is loaded only on the
; path that checks, and the word still drops bit 30. An excluded access keeps
; its check in front of the skip, as without the flag. Without the flag each
; front test reads the fast state itself (the control).

; RUN: echo 'exclude-all g' > %t.spec
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t.spec -tsan-phase-hoist-front -S | FileCheck %s --check-prefix=HOIST
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t.spec -tsan-phase-register-excluded -S | FileCheck %s --check-prefix=REG
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t.spec -S | FileCheck %s --check-prefix=PLAIN --implicit-check-not=tsan.single.h --implicit-check-not=tsan.multi.h

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; Three accesses, no call between: one read at the entry, three branches on it,
; and the fast state loaded only behind each branch.
; HOIST-LABEL: define i32 @straight(
; HOIST:         [[S:%tsan.single.h[0-9]*]] = and i32 %tsan.fs.h{{[0-9]*}}, 1073741824
; HOIST-NOT:     %tsan.single.h{{[0-9]*}} =
; HOIST:         [[M1:%tsan.multi.h[0-9]*]] = icmp eq i32 [[S]], 0
; HOIST-NEXT:    br i1 [[M1]]
; HOIST:         %tsan.fs{{[0-9]*}} = load volatile i32
; HOIST:         %tsan.multi.h{{[0-9]*}} = icmp eq i32 [[S]], 0
; HOIST:         %tsan.multi.h{{[0-9]*}} = icmp eq i32 [[S]], 0
; HOIST-NOT:     %tsan.single.h{{[0-9]*}} =
; HOIST:         ret i32
; PLAIN-LABEL: define i32 @straight(
; PLAIN:         [[F:%tsan.fs[0-9]*]] = load volatile i32
; PLAIN-NEXT:    %tsan.single{{[0-9]*}} = and i32 [[F]], 1073741824
define i32 @straight(ptr %p) sanitize_thread {
  %a = load i32, ptr %p, align 4
  %q = getelementptr inbounds i32, ptr %p, i64 1
  %b = load i32, ptr %q, align 4
  %r = getelementptr inbounds i32, ptr %p, i64 2
  %c = load i32, ptr %r, align 4
  %s = add i32 %a, %b
  %t = add i32 %s, %c
  ret i32 %t
}

; A call between two accesses: the second takes the read made after the call.
; HOIST-LABEL: define i32 @after_call(
; HOIST:         [[S1:%tsan.single.h[0-9]*]] = and i32
; HOIST:         icmp eq i32 [[S1]], 0
; HOIST:         call void @opaque()
; HOIST-NEXT:    [[TP:%[0-9a-z.]+]] = call {{.*}}ptr @llvm.threadlocal.address
; HOIST:         [[S2:%tsan.single.h[0-9]+]] = and i32
; HOIST:         icmp eq i32 [[S2]], 0
; HOIST:         ret i32
declare void @opaque() nounwind
define i32 @after_call(ptr %p, ptr %q) sanitize_thread {
  %a = load i32, ptr %p, align 4
  call void @opaque()
  %b = load i32, ptr %q, align 4
  %s = add i32 %a, %b
  ret i32 %s
}

; A call on one arm of a diamond: the access after the join takes a phi of the
; entry read and the read after the call.
; HOIST-LABEL: define i32 @diamond(
; HOIST:       join:
; HOIST-NEXT:    [[PHI:%tsan.single.h[0-9]*]] = phi i32
; HOIST:         icmp eq i32 [[PHI]], 0
; HOIST:         ret i32
define i32 @diamond(ptr %p, i1 %c) sanitize_thread {
entry:
  br i1 %c, label %left, label %join
left:
  call void @opaque()
  br label %join
join:
  %a = load i32, ptr %p, align 4
  ret i32 %a
}

; An excluded access (exclude-all g) keeps its check in front of the skip: no
; hoisted branch for it, bit 30 masked as without the flag.
; HOIST-LABEL: define i32 @excluded(
; HOIST-NOT:     tsan.multi.h
; HOIST:         %tsan.fs.noskip{{[0-9]*}} = and i32 %tsan.fs{{[0-9]*}}, -1073741825
; HOIST:         ret i32
@g = global i32 0, align 4
define i32 @excluded() sanitize_thread {
  %a = load i32, ptr @g, align 4
  ret i32 %a
}

; The bit is read again after every way control comes back from code that may
; enter the runtime: on both edges of an invoke (the landing pad too), after a
; returns_twice call (a longjmp resumes right after it, and the read runs again),
; after inline asm, and after a call through a pointer. The pass's own cleanup
; turns each of those calls into an invoke, so the read opens its normal
; destination.
; HOIST-LABEL: define i32 @after_invoke(
; HOIST:       ok:
; HOIST-NEXT:    call {{.*}}ptr @llvm.threadlocal.address
; HOIST:       lpad:
; HOIST-NEXT:    landingpad
; HOIST-NEXT:    cleanup
; HOIST-NEXT:    call {{.*}}ptr @llvm.threadlocal.address
; HOIST:         [[SL:%tsan.single.h[0-9]*]] = and i32
; HOIST:         icmp eq i32 [[SL]], 0
declare i32 @__gxx_personality_v0(...)
define i32 @after_invoke(ptr %p) sanitize_thread personality ptr @__gxx_personality_v0 {
entry:
  invoke void @may_throw()
          to label %ok unwind label %lpad
ok:
  %a = load i32, ptr %p, align 4
  ret i32 %a
lpad:
  %lp = landingpad { ptr, i32 } cleanup
  %b = load i32, ptr %p, align 4
  ret i32 %b
}
declare void @may_throw()

; HOIST-LABEL: define i32 @after_setjmp(
; HOIST:         {{call|invoke}} i32 @setjmp(ptr %buf)
; HOIST-NEXT:    to label %[[SJN:[^ ]+]] unwind
; HOIST:       {{^}}[[SJN]]:
; HOIST-NEXT:    call {{.*}}ptr @llvm.threadlocal.address
; HOIST:         [[SJ:%tsan.single.h[0-9]*]] = and i32
; HOIST:         icmp eq i32 [[SJ]], 0
declare i32 @setjmp(ptr) returns_twice
define i32 @after_setjmp(ptr %buf, ptr %p) sanitize_thread {
  %r = call i32 @setjmp(ptr %buf) returns_twice
  %a = load i32, ptr %p, align 4
  %s = add i32 %a, %r
  ret i32 %s
}

; HOIST-LABEL: define i32 @after_asm(
; HOIST:         {{call|invoke}} void asm sideeffect "", ""()
; HOIST-NEXT:    to label %[[ASN:[^ ]+]] unwind
; HOIST:       {{^}}[[ASN]]:
; HOIST-NEXT:    call {{.*}}ptr @llvm.threadlocal.address
; HOIST:         [[SA:%tsan.single.h[0-9]*]] = and i32
; HOIST:         icmp eq i32 [[SA]], 0
define i32 @after_asm(ptr %p) sanitize_thread {
  call void asm sideeffect "", ""()
  %a = load i32, ptr %p, align 4
  ret i32 %a
}

; HOIST-LABEL: define i32 @after_indirect(
; HOIST:         {{call|invoke}} void %fn()
; HOIST-NEXT:    to label %[[INN:[^ ]+]] unwind
; HOIST:       {{^}}[[INN]]:
; HOIST-NEXT:    call {{.*}}ptr @llvm.threadlocal.address
; HOIST:         [[SI:%tsan.single.h[0-9]*]] = and i32
; HOIST:         icmp eq i32 [[SI]], 0
define i32 @after_indirect(ptr %fn, ptr %p) sanitize_thread {
  call void %fn()
  %a = load i32, ptr %p, align 4
  ret i32 %a
}

; __builtin_setjmp (llvm.eh.sjlj.setjmp, no returns_twice) and a memory
; intrinsic (a __tsan_mem* call that may run a pending signal's handler) are
; points where the bit may change too (A47b M1): a read follows each.
; HOIST-LABEL: define i32 @after_sjlj(
; HOIST:         call i32 @llvm.eh.sjlj.setjmp(ptr %buf)
; HOIST-NEXT:    call {{.*}}ptr @llvm.threadlocal.address
; HOIST:         [[SS:%tsan.single.h[0-9]*]] = and i32
; HOIST:         icmp eq i32 [[SS]], 0
declare i32 @llvm.eh.sjlj.setjmp(ptr)
define i32 @after_sjlj(ptr %buf, ptr %p) sanitize_thread {
  %r = call i32 @llvm.eh.sjlj.setjmp(ptr %buf)
  %a = load i32, ptr %p, align 4
  %s = add i32 %a, %r
  ret i32 %s
}

; HOIST-LABEL: define i32 @after_memset(
; HOIST:         @__tsan_memset(
; HOIST-NEXT:    call {{.*}}ptr @llvm.threadlocal.address
; HOIST:         [[SM:%tsan.single.h[0-9]*]] = and i32
; HOIST:         icmp eq i32 [[SM]], 0
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
define i32 @after_memset(ptr %q, ptr %p) sanitize_thread {
  call void @llvm.memset.p0.i64(ptr %q, i8 0, i64 8, i1 false)
  %a = load i32, ptr %p, align 4
  ret i32 %a
}

; -tsan-phase-register-excluded (the runtime's range skip): the module that
; defines an excluded object registers it, kind 4 for exclude-all; without the
; flag it does not (the control is the PLAIN run's constructor).
; REG-LABEL: define internal void @tsan.phase_ctor(
; REG:         call void @__tsan_phase_register(ptr @g, i64 {{[0-9]+}}, i64 {{[0-9]+}}, i64 4, i32 4)
; PLAIN-LABEL: define internal void @tsan.phase_ctor(
; PLAIN-NEXT:    ret void
