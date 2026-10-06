; -tsan-inline-func-entry-exit: the pass emits the fast path of
; __tsan_func_entry/__tsan_func_exit inline -- the trace event at trace_pos, the
; new trace_pos and the shadow-stack push or pop -- and keeps the ordinary call
; only for a trace part's end, where the runtime switches parts and does all of
; it. Volatile throughout, so no later pass merges or deletes any of it.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-func-entry-exit -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-func-entry-exit -tsan-inline-func-exit-max=1 -S | FileCheck %s --check-prefix=MAX1
; RUN: sed -e 's/x86_64-unknown-linux-gnu/aarch64-unknown-linux-gnu/' %s | opt -passes='module(tsan-module),function(tsan)' -tsan-inline-func-entry-exit -S | FileCheck %s --check-prefix=OTHER
; After the rest of the pipeline, every event store and trace_pos store is still there.
; RUN: opt < %s -passes='module(tsan-module),function(tsan),default<O2>' -tsan-inline-func-entry-exit -S | FileCheck %s --check-prefix=O2
; With -tsan-inline-func-exit-unified the returns are merged first: one inline exit per function.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-func-entry-exit -tsan-inline-func-exit-unified -S | FileCheck %s --check-prefix=UNI
; With -tsan-inline-func-exit-cold-unwind the cleanup pad's exit keeps its call; the return's is inline.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-func-entry-exit -tsan-inline-func-exit-cold-unwind -S | FileCheck %s --check-prefix=COLD
; With -tsan-inline-func-entry-exit-max-insts=2, @one (a store and a return) is still inlined, @allocas (four
; instructions) keeps its calls.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-func-entry-exit -tsan-inline-func-entry-exit-max-insts=2 -S | FileCheck %s --check-prefix=SIZE
; With the inline hit test the entry still comes before the first check and the exit after the last.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-func-entry-exit -tsan-inline-hit-test -S | FileCheck %s --check-prefix=N1

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4
declare void @ext() nounwind

; Entry: the return address, the thread at byte 40 of the placeholder, trace_pos
; (byte 24), the part test, the call on its cold side; on the other side the
; event (pc << 2 | 2), trace_pos + 8 and the push onto the shadow stack (byte 16).
; Exit: the same with the word 2 and the pop.
; CHECK-LABEL: define void @one(
; ON:        %[[RA:.*]] = call ptr @llvm.returnaddress(i32 0)
; ON-NEXT:   %[[TP:.*]] = call ptr @llvm.threadlocal.address.p0(ptr @__tsan_thread_placeholder)
; ON-NEXT:   %[[P40:.*]] = getelementptr inbounds i8, ptr %[[TP]], i64 40
; ON-NEXT:   %tsan.thr = load volatile ptr, ptr %[[P40]], align 8, !nosanitize
; ON-NEXT:   %[[P24:.*]] = getelementptr inbounds i8, ptr %tsan.thr, i64 24
; ON-NEXT:   %tsan.tpos = load atomic volatile i64, ptr %[[P24]] monotonic, align 8, !nosanitize
; ON-NEXT:   %tsan.tpos.next = add i64 %tsan.tpos, 8
; ON-NEXT:   %[[AND:.*]] = and i64 %tsan.tpos.next, 4080
; ON-NEXT:   %tsan.tpart.end = icmp eq i64 %[[AND]], 0
; ON-NEXT:   br i1 %tsan.tpart.end, label %[[SLOW:.*]], label %[[FAST:.*]], !prof
; ON:      [[SLOW]]:
; ON-NEXT:   call void @__tsan_func_entry(ptr %[[RA]])
; ON:      [[FAST]]:
; ON-NEXT:   %[[PCI:.*]] = ptrtoint ptr %[[RA]] to i64
; ON-NEXT:   %[[SHL:.*]] = shl i64 %[[PCI]], 2
; ON-NEXT:   %[[W:.*]] = or i64 %[[SHL]], 2
; ON-NEXT:   %[[EV:.*]] = inttoptr i64 %tsan.tpos to ptr
; ON-NEXT:   store volatile i64 %[[W]], ptr %[[EV]], align 8, !nosanitize
; ON-NEXT:   store atomic volatile i64 %tsan.tpos.next, ptr %[[P24]] monotonic, align 8, !nosanitize
; ON-NEXT:   %[[P16:.*]] = getelementptr inbounds i8, ptr %tsan.thr, i64 16
; ON-NEXT:   %tsan.ssp = load volatile ptr, ptr %[[P16]], align 8, !nosanitize
; ON-NEXT:   store volatile i64 %[[PCI]], ptr %tsan.ssp, align 8, !nosanitize
; ON-NEXT:   %[[SPN:.*]] = getelementptr inbounds i64, ptr %tsan.ssp, i64 1
; ON-NEXT:   store volatile ptr %[[SPN]], ptr %[[P16]], align 8, !nosanitize
; ON:        call void @__tsan_write4(ptr @g)
; ON:        call void @__tsan_func_exit()
; ON:        store volatile i64 2, ptr
; ON:        getelementptr i64, ptr %{{.*}}, i64 -1
; ON:        ret void
; OFF:       call void @__tsan_func_entry(
; OFF-NOT:   __tsan_thread_placeholder
; OFF:       call void @__tsan_func_exit()
; SIZE-LABEL: define void @one(
; SIZE:         load atomic volatile i64
; SIZE:         store volatile i64 2, ptr
define void @one() sanitize_thread {
entry:
  store i32 1, ptr @g, align 4
  ret void
}

; Allocas stay in the entry block, above the inline entry.
; CHECK-LABEL: define void @allocas(
; ON:        entry:
; ON-NEXT:   %a = alloca i32
; ON-NEXT:   %b = alloca i64
; ON-NEXT:   call ptr @llvm.returnaddress(i32 0)
; SIZE-LABEL: define void @allocas(
; SIZE-NOT:     load atomic volatile i64
; SIZE:         call void @__tsan_func_entry(
; SIZE:         call void @__tsan_func_exit()
define void @allocas() sanitize_thread {
entry:
  %a = alloca i32, align 4
  %b = alloca i64, align 8
  call void @ext()
  ret void
}

; Two returns: two inline exits; with -tsan-inline-func-exit-max=1 the exits
; keep their calls while the entry is still inline.
; CHECK-LABEL: define void @two_exits(
; ON-COUNT-2: store volatile i64 2, ptr
; ON:        ret void
; MAX1-LABEL: define void @two_exits(
; MAX1:      load atomic volatile i64
; MAX1:      call void @__tsan_func_exit()
; MAX1:      call void @__tsan_func_exit()
; MAX1-NOT:  store volatile i64 2
; MAX1:      ret void
; UNI-LABEL: define void @two_exits(
; UNI-NOT:     store volatile i64 2
; UNI:         br label %tsan.unified.ret
; UNI-NOT:     store volatile i64 2
; UNI:         br label %tsan.unified.ret
; UNI-NOT:     store volatile i64 2
; UNI:       tsan.unified.ret:
; UNI:         store volatile i64 2, ptr
; UNI-NOT:     store volatile i64 2
; UNI:         ret void
define void @two_exits(i1 %c) sanitize_thread {
entry:
  call void @ext()
  br i1 %c, label %a, label %b
a:
  ret void
b:
  store i32 2, ptr @g, align 4
  ret void
}

; Merged returns carry the value through a phi.
; UNI-LABEL: define i32 @three_values(
; UNI-NOT:     store volatile i64 2
; UNI:       tsan.unified.ret:
; UNI-NEXT:    %tsan.ret.value = phi i32 [ 10, %z ], [ 20, %o ], [ 30, %d ]
; UNI:         store volatile i64 2, ptr
; UNI-NOT:     store volatile i64 2
; UNI:         ret i32 %tsan.ret.value
define i32 @three_values(i32 %x) sanitize_thread {
entry:
  store i32 %x, ptr @g, align 4
  switch i32 %x, label %d [ i32 0, label %z
                            i32 1, label %o ]
z:
  ret i32 10
o:
  ret i32 20
d:
  ret i32 30
}

; A return right after a musttail call stays where it is: the function is
; left unmerged (its exit goes before the musttail call, as without the flag).
declare i32 @callee(i32)
; UNI-LABEL: define i32 @with_musttail(
; UNI-NOT:     tsan.unified.ret
; UNI:         musttail call i32 @callee(i32 %x)
; UNI-NEXT:    ret i32
; UNI-NOT:     tsan.unified.ret
; UNI:         ret i32 1
define i32 @with_musttail(i32 %x) sanitize_thread {
entry:
  %c = icmp eq i32 %x, 0
  br i1 %c, label %t, label %r
t:
  %v = musttail call i32 @callee(i32 %x)
  ret i32 %v
r:
  store i32 %x, ptr @g, align 4
  ret i32 1
}

; Another target keeps the calls.
; OTHER-NOT: __tsan_thread_placeholder
; OTHER: call void @__tsan_func_entry(
; OTHER: call void @__tsan_func_exit()

; After -O2 every function still records its entry and exit events.
; O2-LABEL: define void @one(
; O2:        load atomic volatile i64
; O2:        store volatile i64 %{{.*}}, ptr
; O2:        store atomic volatile i64
; O2:        store volatile i64 2, ptr
; O2:        store atomic volatile i64

; With the inline hit test: the entry's trace_pos store precedes the check's
; load of the fast state, and the exit comes after the store.
; N1-LABEL: define void @one(
; N1:        store atomic volatile i64 %tsan.tpos.next,
; N1:        %tsan.fs = load volatile i32, ptr %tsan.thr,
; N1:        call void @__tsan_write4_miss2(
; N1:        store i32 1, ptr @g
; N1:        store volatile i64 2, ptr
; N1:        ret void

declare void @may_throw()

; A call that may throw gets EscapeEnumerator's cleanup pad; its exit is
; inline as well, before the resume.
; CHECK-LABEL: define void @cleanup(
; ON:        invoke void @may_throw()
; ON:        store volatile i64 2, ptr
; ON:        ret void
; ON:        landingpad
; ON-NEXT:     cleanup
; ON:        store volatile i64 2, ptr
; ON:        resume
; OFF:       invoke void @may_throw()
; OFF:       call void @__tsan_func_exit()
; OFF:       ret void
; OFF:       landingpad
; OFF:       call void @__tsan_func_exit()
; OFF:       resume
; COLD-LABEL: define void @cleanup(
; COLD:         invoke void @may_throw()
; COLD:         store volatile i64 2, ptr
; COLD:         ret void
; COLD:         landingpad
; COLD-NEXT:      cleanup
; COLD-NEXT:    call void @__tsan_func_exit()
; COLD-NOT:     store volatile i64 2
; COLD:         resume
define void @cleanup() sanitize_thread {
entry:
  call void @may_throw()
  ret void
}

; With a subprogram the calls on the part-end side keep their locations.
; CHECK-LABEL: define void @with_dbg(
; ON:        call void @__tsan_func_entry(ptr %{{.*}}), !dbg
; ON:        call void @__tsan_func_exit(), !dbg
define void @with_dbg() sanitize_thread !dbg !5 {
entry:
  store i32 3, ptr @g, align 4, !dbg !8
  ret void, !dbg !9
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4}
!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "t.c", directory: "/")
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !{i32 7, !"Dwarf Version", i32 5}
!5 = distinct !DISubprogram(name: "with_dbg", scope: !1, file: !1, line: 1, type: !6, scopeLine: 1, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!6 = !DISubroutineType(types: !7)
!7 = !{null}
!8 = !DILocation(line: 2, column: 5, scope: !5)
!9 = !DILocation(line: 3, column: 1, scope: !5)
