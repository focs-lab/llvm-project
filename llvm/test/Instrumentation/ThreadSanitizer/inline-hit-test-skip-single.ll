; -tsan-inline-hit-test-skip-single: where the pass emits the inline hit test
; (-tsan-inline-hit-test, or -tsan-de-verified's covered accesses), it first
; reads DynSTC-RT's single-mode flag (byte 12 of the thread) and skips the test
; and its miss call while the flag is set. The flag is read at every test,
; after the thread pointer and before the fast state. Accesses that keep their
; call, and every access without the flag, are unchanged. With =miss the flag
; is tested only on a miss, before the call: a hit costs nothing more. With
; =fs the test in front reads the flag's copy, bit 30 of the fast state, which
; is loaded anyway: no load of byte 12, and the fast state moves in front of
; the branch.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single -S | FileCheck %s --check-prefix=ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=front -S | FileCheck %s --check-prefix=ON
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=miss -S | FileCheck %s --check-prefix=MISS
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -S | FileCheck %s --check-prefix=OFF --implicit-check-not=tsan.single
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test-skip-single -S | FileCheck %s --check-prefix=CALLS --implicit-check-not=tsan.single
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-inline-hit-test-skip-single -S | FileCheck %s --check-prefix=VER
; The flag is volatile: a pass after instrumentation must not merge two reads.
; RUN: opt < %s -passes='module(tsan-module),function(tsan),function(gvn)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single -S | FileCheck %s --check-prefix=GVN
; RUN: opt < %s -passes='module(tsan-module),function(tsan),function(gvn)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=miss -S | FileCheck %s --check-prefix=GVN
; In a loop the read stays in the body: it is volatile, so neither LICM nor
; unswitching can take it out.
; RUN: opt < %s -passes='module(tsan-module),function(tsan),function(loop-mssa(licm,simple-loop-unswitch<nontrivial>))' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single -S | FileCheck %s --check-prefix=LOOP
; RUN: opt < %s -passes='module(tsan-module),function(tsan),function(loop-mssa(licm,simple-loop-unswitch<nontrivial>))' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=miss -S | FileCheck %s --check-prefix=LOOP
; The unsound control reads the flag once, at the entry.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single -tsan-inline-hit-test-skip-single-unsound-control -S | FileCheck %s --check-prefix=CTL
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=miss -tsan-inline-hit-test-skip-single-unsound-control -S | FileCheck %s --check-prefix=MISSCTL
; =fs: the same shapes; no load of the flag itself anywhere.
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -S | FileCheck %s --check-prefix=FS --implicit-check-not='i64 12'
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis-dom -tsan-de-verified -tsan-inline-hit-test-skip-single=fs -S | FileCheck %s --check-prefix=FSVER --implicit-check-not='i64 12'
; RUN: opt < %s -passes='module(tsan-module),function(tsan),function(loop-mssa(licm,simple-loop-unswitch<nontrivial>))' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -S | FileCheck %s --check-prefix=FSLOOP
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-inline-hit-test-skip-single-unsound-control -S | FileCheck %s --check-prefix=FSCTL --implicit-check-not='i64 12'

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g4 = global i32 0, align 4
declare void @opaque()

; The flag, the branch around the test, and the test in the branch's taken
; block: the fast state is loaded only there.
; ON-LABEL: @write4(
; ON:         [[THR:%tsan.thr[0-9]*]] = load ptr, ptr {{.*}}!nosanitize
; ON-NEXT:    [[P:%.*]] = getelementptr inbounds i8, ptr [[THR]], i64 12
; ON-NEXT:    [[S:%tsan.single[0-9]*]] = load volatile i32, ptr [[P]], {{.*}}!nosanitize
; ON-NEXT:    [[M:%tsan.multi[0-9]*]] = icmp eq i32 [[S]], 0
; ON-NEXT:    br i1 [[M]], label %[[TEST:[0-9A-Za-z._]+]], label %[[CONT:[0-9A-Za-z._]+]], !prof
; ON:       {{^}}[[TEST]]:
; ON-NEXT:    load volatile i32, ptr [[THR]], {{.*}}!nosanitize
; ON:         call void @__tsan_write4_miss2(ptr [[THR]], ptr @g4,
; ON:       {{^}}[[CONT]]:
; ON-NEXT:    store i32 1, ptr @g4
; The twin without the flag: the same test, entered unconditionally.
; OFF-LABEL: @write4(
; OFF:        [[THR:%tsan.thr[0-9]*]] = load ptr, ptr {{.*}}!nosanitize
; OFF-NEXT:   load volatile i32, ptr [[THR]], {{.*}}!nosanitize
; OFF:        call void @__tsan_write4_miss2(ptr [[THR]], ptr @g4,
; =miss: the test first, unchanged; the flag only in the miss block, in front
; of the call, which it skips.
; MISS-LABEL: @write4(
; MISS:        [[THR:%tsan.thr[0-9]*]] = load ptr, ptr {{.*}}!nosanitize
; MISS-NEXT:   load volatile i32, ptr [[THR]], {{.*}}!nosanitize
; MISS:        load volatile <4 x i32>
; MISS:        br i1 {{.*}}, label %[[MB:[0-9A-Za-z._]+]], label %[[CONT:[0-9A-Za-z._]+]], !prof
; MISS:      {{^}}[[MB]]:
; MISS-NEXT:   [[P:%.*]] = getelementptr inbounds i8, ptr [[THR]], i64 12
; MISS-NEXT:   [[S:%tsan.single[0-9]*]] = load volatile i32, ptr [[P]], {{.*}}!nosanitize
; MISS-NEXT:   [[M:%tsan.multi[0-9]*]] = icmp eq i32 [[S]], 0
; MISS-NEXT:   br i1 [[M]], label %[[CALL:[0-9A-Za-z._]+]], label %[[TAIL:[0-9A-Za-z._]+]], !prof
; MISS:      {{^}}[[CALL]]:
; MISS-NEXT:   call void @__tsan_write4_miss2(ptr [[THR]], ptr @g4,
; The skip edge's block holds nothing but the branch on.
; MISS:      {{^}}[[TAIL]]:
; MISS-NEXT:   br label %[[CONT]]
; MISS:      {{^}}[[CONT]]:
; MISS-NEXT:   store i32 1, ptr @g4
; =fs: the fast state first, its bit 30 tested, and the test in the taken
; block, where the access word is built from the same load.
; FS-LABEL: @write4(
; FS:         [[THR:%tsan.thr[0-9]*]] = load ptr, ptr {{.*}}!nosanitize
; FS-NEXT:    [[FS:%tsan.fs[0-9]*]] = load volatile i32, ptr [[THR]], {{.*}}!nosanitize
; FS-NEXT:    [[S:%tsan.single[0-9]*]] = and i32 [[FS]], 1073741824
; FS-NEXT:    [[M:%tsan.multi[0-9]*]] = icmp eq i32 [[S]], 0
; FS-NEXT:    br i1 [[M]], label %[[TEST:[0-9A-Za-z._]+]], label %[[CONT:[0-9A-Za-z._]+]], !prof
; FS:       {{^}}[[TEST]]:
; FS-NOT:     load volatile i32,
; FS:         or i32 [[FS]],
; FS:         load volatile <4 x i32>
; FS:         call void @__tsan_write4_miss2(ptr [[THR]], ptr @g4,
; FS:       {{^}}[[CONT]]:
; FS-NEXT:    store i32 1, ptr @g4
; No inline test, nothing to skip: the flag alone changes nothing.
; CALLS-LABEL: @write4(
; CALLS:      call void @__tsan_write4(ptr @g4)
define void @write4() sanitize_thread {
  store i32 1, ptr @g4, align 4
  ret void
}

; Around a call, which may create a thread and clear the flag, each test reads
; the flag again. The unsound control reuses the entry's value for both.
; ON-LABEL: @around_call(
; ON:         [[S1:%tsan.single[0-9]*]] = load volatile i32
; ON:         icmp eq i32 [[S1]], 0
; ON:         store i32 1, ptr @g4
; ON:         {{call|invoke}} void @opaque()
; ON:         [[S2:%tsan.single[0-9]*]] = load volatile i32
; ON:         icmp eq i32 [[S2]], 0
; ON:         store i32 2, ptr @g4
; MISS-LABEL: @around_call(
; MISS:        [[S1:%tsan.single[0-9]*]] = load volatile i32
; MISS:        call void @__tsan_write4_miss2(
; MISS:        store i32 1, ptr @g4
; MISS:        {{call|invoke}} void @opaque()
; MISS:        [[S2:%tsan.single[0-9]*]] = load volatile i32
; MISS:        call void @__tsan_write4_miss2(
; MISS:        store i32 2, ptr @g4
; GVN-LABEL: @around_call(
; GVN-COUNT-2: %tsan.single{{[0-9]*}} = load volatile i32
; GVN-LABEL: @covered(
; CTL-LABEL: @around_call(
; CTL:        %tsan.single.entry = load volatile i32
; CTL-NOT:    %tsan.single{{[0-9]*}} =
; CTL:        icmp eq i32 %tsan.single.entry, 0
; CTL:        store i32 1, ptr @g4
; CTL:        {{call|invoke}} void @opaque()
; CTL-NOT:    %tsan.single{{[0-9]*}} =
; CTL:        icmp eq i32 %tsan.single.entry, 0
; CTL:        store i32 2, ptr @g4
; FS-LABEL: @around_call(
; FS:         [[F1:%tsan.fs[0-9]*]] = load volatile i32
; FS-NEXT:    [[S1:%tsan.single[0-9]*]] = and i32 [[F1]], 1073741824
; FS-NEXT:    icmp eq i32 [[S1]], 0
; FS:         store i32 1, ptr @g4
; FS:         {{call|invoke}} void @opaque()
; FS:         [[F2:%tsan.fs[0-9]*]] = load volatile i32
; FS-NEXT:    [[S2:%tsan.single[0-9]*]] = and i32 [[F2]], 1073741824
; FS-NEXT:    icmp eq i32 [[S2]], 0
; FS:         store i32 2, ptr @g4
; The control tests the bit of the fast state loaded at the entry; each test
; still loads its own fast state for the access word.
; FSCTL-LABEL: @around_call(
; FSCTL:      %tsan.fs.entry = load volatile i32
; FSCTL-NEXT: %tsan.single.entry = and i32 %tsan.fs.entry, 1073741824
; FSCTL-NOT:  %tsan.single{{[0-9]*}} =
; FSCTL:      %tsan.fs{{[0-9]*}} = load volatile i32
; FSCTL-NEXT: icmp eq i32 %tsan.single.entry, 0
; FSCTL:      store i32 1, ptr @g4
; FSCTL:      {{call|invoke}} void @opaque()
; FSCTL-NOT:  %tsan.single{{[0-9]*}} =
; FSCTL:      icmp eq i32 %tsan.single.entry, 0
; FSCTL:      store i32 2, ptr @g4
; MISSCTL-LABEL: @around_call(
; MISSCTL:    %tsan.single.entry = load volatile i32
; MISSCTL-NOT: %tsan.single{{[0-9]*}} =
; MISSCTL:    icmp eq i32 %tsan.single.entry, 0
; MISSCTL:    call void @__tsan_write4_miss2(
; MISSCTL:    {{call|invoke}} void @opaque()
; MISSCTL-NOT: %tsan.single{{[0-9]*}} =
; MISSCTL:    icmp eq i32 %tsan.single.entry, 0
; MISSCTL:    call void @__tsan_write4_miss2(
define void @around_call() sanitize_thread {
  store i32 1, ptr @g4, align 4
  call void @opaque()
  store i32 2, ptr @g4, align 4
  ret void
}

; -tsan-de-verified without -tsan-inline-hit-test: the covered second write
; keeps an inline test, which skips; the first keeps its call, which does not.
; VER-LABEL: @covered(
; VER:        call void @__tsan_write4(ptr @g4)
; VER-NEXT:   store i32 1, ptr @g4
; VER:        [[S:%tsan.single[0-9]*]] = load volatile i32
; VER-NEXT:   icmp eq i32 [[S]], 0
; VER:        call void @__tsan_write4_miss2(
; VER:        store i32 2, ptr @g4
; FSVER-LABEL: @covered(
; FSVER:      call void @__tsan_write4(ptr @g4)
; FSVER-NEXT: store i32 1, ptr @g4
; FSVER:      [[F:%tsan.fs[0-9]*]] = load volatile i32
; FSVER-NEXT: [[S:%tsan.single[0-9]*]] = and i32 [[F]], 1073741824
; FSVER-NEXT: icmp eq i32 [[S]], 0
; FSVER:      call void @__tsan_write4_miss2(
; FSVER:      store i32 2, ptr @g4
define void @covered() sanitize_thread {
  store i32 1, ptr @g4, align 4
  store i32 2, ptr @g4, align 4
  ret void
}

; LOOP-LABEL: @loop(
; LOOP-NOT:   %tsan.single{{[0-9]*}} = load volatile
; LOOP:       {{^}}loop:
; LOOP:       %tsan.single{{[0-9]*}} = load volatile i32
; LOOP:       store i32 %i, ptr @g4
; LOOP:       br i1 %done, label %exit, label %loop
; FSLOOP-LABEL: @loop(
; FSLOOP-NOT: %tsan.fs{{[0-9]*}} = load volatile
; FSLOOP:     {{^}}loop:
; FSLOOP:     [[F:%tsan.fs[0-9]*]] = load volatile i32
; FSLOOP-NEXT: and i32 [[F]], 1073741824
; FSLOOP:     store i32 %i, ptr @g4
; FSLOOP:     br i1 %done, label %exit, label %loop
define void @loop(i32 %n) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr @g4, align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}
