; R3: a module the phase guard is active in, built without the inline hit test,
; calls the phase entries (__tsan_phase_read/write{1,2,4,8}) exactly where the
; inline -tsan-inline-hit-test-skip-single=fs test would skip, and the plain
; entries everywhere else.
;
; (EQ) Per function, the number of fs-skip tests (tsan.multi) in the inline build
; equals the number of phase-entry calls in the R3 build, and the two builds
; check the same number of accesses; run on this module and on the inputs of
; phase-guard-lockscope.ll (lock-scoped lists, registered mutexes).
; (CASES) Each kind the inline test does not skip keeps its plain entry: an
; excluded object, an exclude-writes object's write (its read, the twin, takes a
; phase entry), an unaligned access, a 16-byte access, a volatile access under
; -tsan-distinguish-volatile (without the flag it is plain and takes a phase
; entry, as the inline test skips it), a compound read-write.
; (NONE) No phase entry with -tsan-preserve-most-entries, -tsan-batch-checks, an
; explicit skip-single=front, a spec that fails to load, a target other than
; x86-64 Linux, or no phase options at all.
; (The loop guard, whose accesses never reach emitCheck, is rejected:
; loop-guard.ll.)

; RUN: rm -rf %t && split-file %s %t
; RUN: echo 'exclude-all g' > %t/one.spec
; RUN: echo 'exclude-writes w' >> %t/one.spec
; DEFINE: %{tsan} = opt -passes='module(tsan-module),function(tsan)' -tsan-phase-quiet-words -tsan-phase-hoist-front
; RUN: %{tsan} -tsan-phase-guard-spec=%t/one.spec -S < %t/m.ll > %t/r3.ll
; RUN: %{tsan} -tsan-inline-hit-test -tsan-phase-guard-spec=%t/one.spec -S < %t/m.ll > %t/inl.ll
; RUN: %python %t/eq.py %t/inl.ll %t/r3.ll | FileCheck %s --check-prefix=EQ
; RUN: FileCheck %s --check-prefix=CASES < %t/r3.ll
; RUN: %{tsan} -tsan-distinguish-volatile -tsan-phase-guard-spec=%t/one.spec -S < %t/m.ll | FileCheck %s --check-prefix=VOLFLAG
; RUN: %{tsan} -tsan-compound-read-before-write -tsan-phase-guard-spec=%t/one.spec -S < %t/m.ll | FileCheck %s --check-prefix=COMPOUND

; Inputs of other phase tests in which some accesses skip and some do not: a
; lock-scoped list touched outside its mutex, a config table's stored pointer,
; a whole program with a derived spec's shapes, a spec's excluded objects.
; DEFINE: %{eq} = %{tsan} -tsan-phase-guard-spec=%t/x/$spec -S < %t/x/$f.ll > %t/x/$f.r3 2>/dev/null && %{tsan} -tsan-inline-hit-test -tsan-phase-guard-spec=%t/x/$spec -S < %t/x/$f.ll > %t/x/$f.inl 2>/dev/null && %python %t/eq.py %t/x/$f.inl %t/x/$f.r3
; RUN: mkdir -p %t/x && split-file %S/phase-guard-lockscope.ll %t/x
; RUN: spec=ls.spec; for f in callee vol-index alias jobs-field; do %{eq}; done | FileCheck %s --check-prefix=LSEQ
; RUN: mkdir -p %t/y && split-file %S/phase-guard-config-table.ll %t/y && cp %t/y/stored.ll %t/y/cfg.spec %t/x/
; RUN: spec=cfg.spec; f=stored; %{eq} | FileCheck %s --check-prefix=CFGEQ
; RUN: mkdir -p %t/z && split-file %S/phase-guard-derive.ll %t/z && cp %t/z/base.ll %t/x/dbase.ll && cp %t/z/config.ll %t/x/dconfig.ll && cp %t/z/cfg.spec %t/x/dcfg.spec
; RUN: spec=dcfg.spec; for f in dbase dconfig; do %{eq}; done | FileCheck %s --check-prefix=DEQ
; RUN: mkdir -p %t/w && split-file %S/phase-guard-a51.ll %t/w && cp %t/w/m1.ll %t/x/a51m1.ll && cp %t/w/cfg.spec %t/x/a51cfg.spec
; RUN: spec=a51cfg.spec; f=a51m1; %{eq} | FileCheck %s --check-prefix=A51EQ

; RUN: %{tsan} -tsan-preserve-most-entries -tsan-phase-guard-spec=%t/one.spec -S < %t/m.ll | FileCheck %s --check-prefix=NONE --implicit-check-not='@__tsan_phase_read' --implicit-check-not='@__tsan_phase_write'
; RUN: %{tsan} -tsan-batch-checks -tsan-phase-guard-spec=%t/one.spec -S < %t/m.ll | FileCheck %s --check-prefix=NONE --implicit-check-not='@__tsan_phase_read' --implicit-check-not='@__tsan_phase_write'
; RUN: %{tsan} -tsan-inline-hit-test-skip-single=front -tsan-phase-guard-spec=%t/one.spec -S < %t/m.ll | FileCheck %s --check-prefix=NONE --implicit-check-not='@__tsan_phase_read' --implicit-check-not='@__tsan_phase_write'
; RUN: %{tsan} -tsan-phase-guard-spec=%t/missing.spec -S < %t/m.ll 2>/dev/null | FileCheck %s --check-prefix=NONE --implicit-check-not='@__tsan_phase_read' --implicit-check-not='@__tsan_phase_write'
; RUN: %{tsan} -mtriple=aarch64-unknown-linux-gnu -tsan-phase-guard-spec=%t/one.spec -S < %t/m.ll | FileCheck %s --check-prefix=NONE --implicit-check-not='@__tsan_phase_read' --implicit-check-not='@__tsan_phase_write'
; RUN: opt -passes='module(tsan-module),function(tsan)' -S < %t/m.ll | FileCheck %s --check-prefix=NONE --implicit-check-not='@__tsan_phase_read' --implicit-check-not='@__tsan_phase_write'

; EQ: functions 7, skip sites 6 = phase entries 6, checks 10 = 10, mismatches 0
; LSEQ: functions {{[0-9]+}}, skip sites 1 = phase entries 1, checks 2 = 2, mismatches 0
; LSEQ: functions {{[0-9]+}}, skip sites 3 = phase entries 3, checks 4 = 4, mismatches 0
; LSEQ: functions {{[0-9]+}}, skip sites 1 = phase entries 1, checks 2 = 2, mismatches 0
; LSEQ: functions {{[0-9]+}}, skip sites 1 = phase entries 1, checks 3 = 3, mismatches 0
; CFGEQ: skip sites 1 = phase entries 1, checks 2 = 2, mismatches 0
; DEQ: skip sites 28 = phase entries 28, checks 49 = 49, mismatches 0
; DEQ: skip sites 4 = phase entries 4, checks 5 = 5, mismatches 0
; A51EQ: skip sites 1 = phase entries 1, checks 4 = 4, mismatches 0

; CASES-LABEL: define void @plain(
; CASES: call void @__tsan_phase_read4(ptr @x)
; CASES: call void @__tsan_phase_read1(ptr @b)
; CASES: call void @__tsan_phase_write8(ptr %p)
; CASES-LABEL: define void @excluded(
; CASES: call void @__tsan_read4(ptr @g)
; CASES-LABEL: define {{.*}}@writes_only(
; CASES: call void @__tsan_phase_read4(ptr @w)
; CASES-LABEL: define void @writes_only_w(
; CASES: call void @__tsan_write4(ptr @w)
; CASES-LABEL: define void @odd(
; CASES: call void @__tsan_unaligned_read4(ptr %p)
; CASES: call void @__tsan_read16(ptr @q)
; CASES-LABEL: define {{.*}}@vol(
; CASES: call void @__tsan_phase_read4(ptr @v)
; CASES: call void @__tsan_phase_init(i64 {{-?[0-9]+}}, i32 3)

; VOLFLAG-LABEL: define {{.*}}@vol(
; VOLFLAG: call void @__tsan_volatile_read4(ptr @v)
; COMPOUND-LABEL: define void @rmw(
; COMPOUND: call void @__tsan_read_write4(ptr @x)

; NONE-LABEL: define void @plain(

;--- eq.py
import re, sys
def per_fn(path, pat):
    out, fn = {}, None
    for l in open(path):
        m = re.match(r'define .*@([\w.]+)\(', l)
        if m: fn = m.group(1); out[fn] = [0, 0]; continue
        if fn is None: continue
        if l.startswith('}'): fn = None; continue
        if re.search(pat, l): out[fn][0] += 1
        if re.search(r'call void @__tsan_(phase_)?(unaligned_|volatile_)?(read|write)(_write)?\d+\(|%tsan\.fs\d* = load volatile', l): out[fn][1] += 1
    return out
inl = per_fn(sys.argv[1], r'%tsan\.multi(\.h)?\d* = icmp')
r3 = per_fn(sys.argv[2], r'call void @__tsan_phase_(read|write)\d\(')
fns = sorted(f for f in inl if f in r3 and not f.startswith('tsan.'))
bad = [f for f in fns if inl[f][0] != r3[f][0]]
for f in bad: print('mismatch', f, inl[f][0], r3[f][0])
print(f'functions {len(fns)}, skip sites {sum(inl[f][0] for f in fns)} = phase entries {sum(r3[f][0] for f in fns)}, '
      f'checks {sum(inl[f][1] for f in fns)} = {sum(r3[f][1] for f in fns)}, mismatches {len(bad)}')

;--- m.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@x = global i32 0
@g = global i32 0
@w = global i32 0
@b = global i8 0
@q = global i128 0
@v = global i32 0

declare void @opaque()

define void @plain(ptr %p) sanitize_thread {
  %a = load i32, ptr @x
  %c = load i8, ptr @b
  call void @opaque()
  store i64 0, ptr %p, align 8
  ret void
}

define void @excluded() sanitize_thread {
  %a = load i32, ptr @g
  call void @opaque()
  ret void
}

define i32 @writes_only() sanitize_thread {
  %a = load i32, ptr @w
  ret i32 %a
}

define void @writes_only_w(i32 %a) sanitize_thread {
  store i32 %a, ptr @w
  ret void
}

define void @odd(ptr %p) sanitize_thread {
  %u = load i32, ptr %p, align 1
  %q = load i128, ptr @q, align 16
  ret void
}

define i32 @vol() sanitize_thread {
  %a = load volatile i32, ptr @v
  ret i32 %a
}

define void @rmw() sanitize_thread {
  %a = load i32, ptr @x
  %b = add i32 %a, 1
  store i32 %b, ptr @x
  ret void
}
