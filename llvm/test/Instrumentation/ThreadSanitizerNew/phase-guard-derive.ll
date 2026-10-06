; Phase guard, the derived spec (AUTO-BIO) on a model of Redis's bio thread.
; The program below is a linked model (zmalloc, adlist, server, setcpuaffinity,
; config, bio and networking units, clang -O2 -g): bioInit creates the bio
; lists and starts bioProcessBackgroundJobs, which sets its affinity from
; server.bio_cpulist, logs at server.verbosity and then works on bio_jobs and
; bio_pending under bio_mutex; bioCollectDone drains bio_done under the same
; mutex; config.c's static_configs holds &server.bio_cpulist and
; &server.verbosity; IOThreadMain names its thread with snprintf and
; pthread_setname_np. With an empty spec, tsan-phase-summary's derivation
; report lists every line of the hand-written spec this program needs, and
; nothing for IOThreadMain or bio_newjob_cond.
;
; Each twin changes the model in one place, so that one rule refuses (or, for
; the helper and fresh rules, a positive twin adds one line), and the report
; must differ from the base report in exactly that line. A line starting with
; ";Mk " belongs to twin k only; a line ending in ";-Mk" is left out of it.
;   M1  startup-helper  the start calls noteStart, which writes a global: the
;                       helper is dropped and its call keeps a latch, so the
;                       later read of server.verbosity is no longer on a
;                       clean path and its exclusion goes (7 latches)
;   M2  lock-scoped     bioCollectDone hands bio_done's list to
;                       listAddNodeTail before it takes the mutex
;   M3  lock-scoped     bioInit stores a list it did not create into bio_done
;   M4  exclude-writes  the second read of server.verbosity is reached only on
;                       an error path that returns: it stays a latch (6)
;   M5  start-routine   the routine names itself at its entry, as IOThreadMain
;                       does: no clean start, nothing is derived
;   M6  config-table    loadConfig stores a member pointer read from the table:
;                       config.c's unit check refuses the table, so the
;                       derivation drops it and the exclusions it holds; the
;                       start then reads server.bio_cpulist on every path, so
;                       nothing is derived (the unit's refusal of that shape is
;                       phase-guard-config-table.ll's and phase-guard-a48b.ll's)
;   M7  lock-scoped-helper  under the mutex bio_done's list goes to listRotate,
;                       which keeps it: refused, so bio_done is not lock-scoped
;   M8  (positive twin of M7) listRotate does not keep it: a helper line is added
;   M9  fresh           under the mutex bio_done gets doneCreate's list, and
;                       doneCreate keeps a copy: refused, bio_done goes
;   M10 (positive twin of M9) doneCreate keeps none: a fresh line is added
;
; Enforcement: -tsan-phase-derive needs -tsan-phase-config-table-proof, in the
; whole-program pass and in every unit (A60 M1: a table never rests on
; CFG-TABLE). The model's debug info has no dict types, so its table cannot be
; proved (phase-guard-cfgproof.ll covers the proof): under the flag the
; derivation drops it with the exclusions it holds, and bio's start is no
; longer clean (REPP). The record is therefore written for nc.ll, the model
; with static_configs holding no member addresses (no table; both exclusions
; stay): the summary writes the derived lines, their digest and the base
; spec's hash; bio.c's unit, compiled with an empty spec and the same flags,
; reads them and attests the routine. Without the derived lines in the record,
; with one line changed, or with another base spec, the unit refuses. A table
; the spec file names, which the record cannot prove, makes config.c refuse
; under -tsan-phase-derive (CFGREQ).

; DEFINE: %{rep} = opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/rr -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/empty.spec -tsan-phase-derive-report
; DEFINE: %{unit} = opt -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-quiet-words -tsan-use-analysis-summaries -tsan-summary-id=t1 -tsan-phase-derive -tsan-phase-config-table-proof -tsan-phase-program-digest=0 -pass-remarks=tsan -S

; RUN: rm -rf %t && split-file %s %t
; RUN: %{rep} %t/base.ll 2>/dev/null > %t/m0.rep
; RUN: FileCheck %s --check-prefix=REP --input-file=%t/m0.rep --implicit-check-not='{{^[^#].*IOThreadMain}}' --implicit-check-not=bio_newjob_cond
; RUN: grep -v '^#' %t/m0.rep > %t/m0.rules

; RUN: sed -e 's/^;M1 //' %t/base.ll > %t/m1.ll
; RUN: %{rep} %t/m1.ll 2>/dev/null > %t/m1.rep
; RUN: FileCheck %s --check-prefix=LAT1 --input-file=%t/m1.rep
; RUN: grep -v '^#' %t/m1.rep | not diff %t/m0.rules - | FileCheck %s --check-prefix=D1 --implicit-check-not='{{^[<>]}}'
; RUN: sed -e 's/^;M2 //' %t/base.ll > %t/m2.ll
; RUN: %{rep} %t/m2.ll 2>/dev/null | grep -v '^#' | not diff %t/m0.rules - | FileCheck %s --check-prefix=D2 --implicit-check-not='{{^[<>]}}'
; RUN: sed -e 's/^;M3 //' -e '/;-M3$/d' %t/base.ll > %t/m3.ll
; RUN: %{rep} %t/m3.ll 2>/dev/null | grep -v '^#' | not diff %t/m0.rules - | FileCheck %s --check-prefix=D3 --implicit-check-not='{{^[<>]}}'
; RUN: sed -e 's/^;M4 //' -e '/;-M4$/d' %t/base.ll > %t/m4.ll
; RUN: %{rep} %t/m4.ll 2>/dev/null > %t/m4.rep
; RUN: FileCheck %s --check-prefix=LAT4 --input-file=%t/m4.rep
; RUN: grep -v '^#' %t/m4.rep | not diff %t/m0.rules - | FileCheck %s --check-prefix=D4 --implicit-check-not='{{^[<>]}}'
; RUN: sed -e 's/^;M5 //' %t/base.ll > %t/m5.ll
; RUN: %{rep} %t/m5.ll 2>/dev/null | FileCheck %s --check-prefix=REP5 --implicit-check-not='{{^[^#]}}'
; RUN: sed -e 's/^;M6 //' %t/base.ll > %t/m6.ll
; RUN: %{rep} %t/m6.ll 2>/dev/null > %t/m6.rep
; RUN: FileCheck %s --check-prefix=REP6 --input-file=%t/m6.rep --implicit-check-not='{{^[a-z]}}'
; RUN: sed -e 's/^;M7 //' %t/base.ll > %t/m7.ll
; RUN: %{rep} %t/m7.ll 2>/dev/null | grep -v '^#' | not diff %t/m0.rules - | FileCheck %s --check-prefix=D7 --implicit-check-not='{{^[<>]}}'
; RUN: sed -e 's/^;M8 //' %t/base.ll > %t/m8.ll
; RUN: %{rep} %t/m8.ll 2>/dev/null | grep -v '^#' | not diff %t/m0.rules - | FileCheck %s --check-prefix=D8 --implicit-check-not='{{^[<>]}}'
; RUN: sed -e 's/^;M9 //' %t/base.ll > %t/m9.ll
; RUN: %{rep} %t/m9.ll 2>/dev/null | grep -v '^#' | not diff %t/m0.rules - | FileCheck %s --check-prefix=D9 --implicit-check-not='{{^[<>]}}'
; RUN: sed -e 's/^;M10 //' %t/base.ll > %t/m10.ll
; RUN: %{rep} %t/m10.ll 2>/dev/null | grep -v '^#' | not diff %t/m0.rules - | FileCheck %s --check-prefix=D10 --implicit-check-not='{{^[<>]}}'

; The proof flag is required.
; RUN: not opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/req -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/empty.spec -tsan-phase-derive %t/base.ll 2>&1 | FileCheck %s --check-prefix=REQ
; RUN: not opt -passes='module(tsan-module),function(tsan)' -tsan-phase-guard-spec=%t/empty.spec -tsan-phase-derive -S < %t/bio.ll 2>&1 | FileCheck %s --check-prefix=REQ
; Under it, the report drops the model's table and what rested on it.
; RUN: %{rep} -tsan-phase-config-table-proof %t/base.ll 2>/dev/null | FileCheck %s --check-prefix=REPP --implicit-check-not='{{^[^#]}}'

; The record (nc.ll): the derived lines, sorted, their digest and the base.
; RUN: sed -e '/^@static_configs = /s/ptr getelementptr (i8, ptr @server, i64 [0-9]*)/ptr null/g' %t/base.ll > %t/nc.ll
; RUN: not diff %t/base.ll %t/nc.ll > /dev/null
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/rec -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/empty.spec -tsan-phase-derive -tsan-phase-config-table-proof %t/nc.ll
; RUN: FileCheck %s --check-prefix=REC --input-file=%t/rec/phase_summary.txt --implicit-check-not=config-table
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/norec -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/empty.spec %t/nc.ll 2>/dev/null
; RUN: FileCheck %s --check-prefix=NOREC-SUM --input-file=%t/norec/phase_summary.txt
; RUN: mkdir -p %t/tam
; RUN: sed -e 's/^phase-derived lock-scoped bio_jobs bio_mutex$/phase-derived lock-scoped bio_pending bio_mutex/' %t/rec/phase_summary.txt > %t/tam/phase_summary.txt
; RUN: not diff %t/rec/phase_summary.txt %t/tam/phase_summary.txt
; RUN: mkdir -p %t/obase
; RUN: sed -e 's/^phase-derived-base .*/phase-derived-base 0/' %t/rec/phase_summary.txt > %t/obase/phase_summary.txt
; RUN: not diff %t/rec/phase_summary.txt %t/obase/phase_summary.txt
; A record for a spec file that names the table: it has no proof line for it.
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/cfgrec -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec -tsan-phase-derive -tsan-phase-config-table-proof %t/base.ll 2>&1 | FileCheck %s --check-prefix=RECW

; The units: bio.c attests with the record and refuses without it, with the
; changed line, or with a record derived on top of another spec file; config.c
; refuses the spec file's unproved table.
; RUN: %{unit} -tsan-phase-guard-spec=%t/empty.spec -tsan-summary-dir=%t/rec < %t/bio.ll 2>&1 | FileCheck %s --check-prefix=UNIT --implicit-check-not='phase guard refused'
; RUN: %{unit} -tsan-phase-guard-spec=%t/empty.spec -tsan-summary-dir=%t/norec < %t/bio.ll 2>&1 | FileCheck %s --check-prefix=UNIT-NOREC --implicit-check-not='call void @__tsan_phase_attest'
; RUN: %{unit} -tsan-phase-guard-spec=%t/empty.spec -tsan-summary-dir=%t/tam < %t/bio.ll 2>&1 | FileCheck %s --check-prefix=UNIT-TAM --implicit-check-not='call void @__tsan_phase_attest'
; RUN: %{unit} -tsan-phase-guard-spec=%t/empty.spec -tsan-summary-dir=%t/obase < %t/bio.ll 2>&1 | FileCheck %s --check-prefix=UNIT-OBASE --implicit-check-not='call void @__tsan_phase_attest'
; RUN: %{unit} -tsan-phase-guard-spec=%t/cfg.spec -tsan-summary-dir=%t/cfgrec < %t/config.ll 2>&1 | FileCheck %s --check-prefix=CFGREQ

; REP:      start-routine bioProcessBackgroundJobs
; REP-NEXT: startup-helper redisSetCpuAffinity
; REP-NEXT: startup-helper makeThreadKillable
; REP-NEXT: startup-helper setcpuaffinity
; REP-NEXT: exclude-writes server.bio_cpulist @16:8
; REP-NEXT: exclude-writes server.verbosity @8:4
; REP-NEXT: config-table static_configs data
; REP-NEXT: lock-scoped bio_done bio_mutex
; REP-NEXT: lock-scoped bio_jobs bio_mutex
; REP-NEXT: lock-scoped bio_pending bio_mutex
; REP-NEXT: lock-scoped-helper listDelNode 0
; REP-NEXT: lock-scoped-helper listAddNodeTail 0
; REP-NEXT: fresh listCreate
; REP-NEXT: # bioProcessBackgroundJobs: 4 latch(es)
; REP:      # note: dropped _serverLog: startup helper _serverLog reads memory that is not its own
; REP:      # note: start-routine IOThreadMain left to the automatic rule: no clean start

; LAT1: # bioProcessBackgroundJobs: 7 latch(es)
; LAT1: # note: dropped noteStart: startup helper noteStart writes memory that is not its stack
; D1:   < exclude-writes server.verbosity @8:4
; D2:   < lock-scoped bio_done bio_mutex
; D3:   < lock-scoped bio_done bio_mutex
; LAT4: # bioProcessBackgroundJobs: 6 latch(es)
; REP5: # note: start-routine bioProcessBackgroundJobs left to the automatic rule: no clean start
; D4:   < exclude-writes server.verbosity @8:4
; REP6: # note: config-table static_configs dropped with its exclusions: loadConfig: the member-pointer field of static_configs holds a member pointer that is stored to memory
; REP6: # note: start-routine bioProcessBackgroundJobs left to the automatic rule: no clean start
; D7:   < lock-scoped bio_done bio_mutex
; D8:   > lock-scoped-helper listRotate 0
; D9:   < lock-scoped bio_done bio_mutex
; D10:  > fresh doneCreate

; REQ:       tsan phase guard: -tsan-phase-derive needs -tsan-phase-config-table-proof
; REPP: # note: config-table static_configs dropped with its exclusions: not proved over the whole program: the debug info has no single layout of dict, dictEntry and dictType
; REPP: # note: start-routine bioProcessBackgroundJobs left to the automatic rule: no clean start
; RECW:      warning: tsan phase guard: config-table static_configs is not proved over the whole program: the debug info has no single layout of dict, dictEntry and dictType
; REC:       phase-derived exclude-writes server.bio_cpulist @16:8
; REC-NEXT:  phase-derived exclude-writes server.verbosity @8:4
; REC-NEXT:  phase-derived fresh listCreate
; REC-NEXT:  phase-derived lock-scoped bio_done bio_mutex
; REC-NEXT:  phase-derived lock-scoped bio_jobs bio_mutex
; REC-NEXT:  phase-derived lock-scoped bio_pending bio_mutex
; REC-NEXT:  phase-derived lock-scoped-helper listAddNodeTail 0
; REC-NEXT:  phase-derived lock-scoped-helper listDelNode 0
; REC-NEXT:  phase-derived start-routine bioProcessBackgroundJobs
; REC-NEXT:  phase-derived startup-helper makeThreadKillable
; REC-NEXT:  phase-derived startup-helper redisSetCpuAffinity
; REC-NEXT:  phase-derived startup-helper setcpuaffinity
; REC-NEXT:  phase-derived-base {{[0-9A-F]+$}}
; REC-NEXT:  phase-derived-spec {{[0-9A-F]+$}}
; NOREC-SUM:     # tsan-summary-id: t1
; NOREC-SUM-NOT: derived

; UNIT:      remark: tsan phase guard: bioProcessBackgroundJobs's start has 4 latch(es): the guard goes off if one runs
; UNIT-LABEL: define internal void @tsan.phase_ctor(
; UNIT:      call void @__tsan_phase_attest(i32 1, ptr @bioProcessBackgroundJobs, i64 {{-?[0-9]+}})
; UNIT-NOREC: warning: tsan phase guard refused: -tsan-phase-derive: no derived spec in the whole-program record; the guard is turned off at run time
; UNIT-TAM:   warning: tsan phase guard refused: -tsan-phase-derive: the whole-program record's derived lines do not match their digest; the guard is turned off at run time
; UNIT-OBASE: warning: tsan phase guard refused: -tsan-phase-derive: the whole-program record was derived on top of another spec file; the guard is turned off at run time
; CFGREQ: warning: tsan phase guard refused: config-table static_configs is not proved over the whole program (no line for it and this source in the whole-program record); the guard is turned off at run time

;--- ext.txt
# tsan-external-symbols v1

;--- empty.spec
# AUTO: an empty phase-guard spec

;--- cfg.spec
config-table static_configs data

;--- base.ll
source_filename = "llvm-link"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.standardConfig = type { ptr, ptr, i32 }
%union.pthread_mutex_t = type { %struct.__pthread_mutex_s }
%struct.__pthread_mutex_s = type { i32, i32, i32, i32, i32, i16, i16, %struct.__pthread_internal_list }
%struct.__pthread_internal_list = type { ptr, ptr }
%union.pthread_cond_t = type { %struct.__pthread_cond_s }
%struct.__pthread_cond_s = type { %union.__atomic_wide_counter, %union.__atomic_wide_counter, [2 x i32], [2 x i32], i32, i32, [2 x i32] }
%union.__atomic_wide_counter = type { i64 }
%struct.redisServer = type { i64, i32, ptr, i64 }
%struct.cpu_set_t = type { [16 x i64] }

@llvm.used = appending global [7 x ptr] [ptr @tsan.module_ctor, ptr @tsan.module_ctor.2, ptr @tsan.module_ctor.5, ptr @tsan.module_ctor.8, ptr @tsan.module_ctor.14, ptr @tsan.module_ctor.17, ptr @tsan.module_ctor.24], section "llvm.metadata"
@llvm.global_ctors = appending global [7 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor, ptr null }, { i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor.2, ptr null }, { i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor.5, ptr null }, { i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor.8, ptr null }, { i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor.14, ptr null }, { i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor.17, ptr null }, { i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor.24, ptr null }]
@stderr = external local_unnamed_addr global ptr, align 8
@.str = private unnamed_addr constant [7 x i8] c"%d %s\0A\00", align 1, !dbg !0
@.str.12 = private unnamed_addr constant [12 x i8] c"bio-cpulist\00", align 1, !dbg !7
@.str.1 = private unnamed_addr constant [6 x i8] c"dirty\00", align 1, !dbg !13
@static_configs = dso_local local_unnamed_addr global [3 x %struct.standardConfig] [%struct.standardConfig { ptr @.str.12, ptr getelementptr (i8, ptr @server, i64 16), i32 0 }, %struct.standardConfig { ptr @.str.1, ptr getelementptr (i8, ptr @server, i64 24), i32 0 }, %struct.standardConfig zeroinitializer], align 16, !dbg !18
@bio_mutex = internal global [3 x %union.pthread_mutex_t] zeroinitializer, align 16, !dbg !37
@bio_newjob_cond = internal global [3 x %union.pthread_cond_t] zeroinitializer, align 16, !dbg !59
@bio_jobs = internal unnamed_addr global [3 x ptr] zeroinitializer, align 16, !dbg !97
@bio_done = internal unnamed_addr global [3 x ptr] zeroinitializer, align 16, !dbg !119
@bio_pending = internal unnamed_addr global [3 x i64] zeroinitializer, align 16, !dbg !116
@.str.21 = private unnamed_addr constant [35 x i8] c"bio thread started with wrong type\00", align 1, !dbg !44
@.str.1.22 = private unnamed_addr constant [19 x i8] c"can't mask SIGALRM\00", align 1, !dbg !49
@.str.26 = private unnamed_addr constant [11 x i8] c"io_thd_%ld\00", align 1, !dbg !150
@server = dso_local global %struct.redisServer zeroinitializer, align 8, !dbg !156
@io_threads_pending = dso_local local_unnamed_addr global [2 x i64] zeroinitializer, align 16, !dbg !178
@io_threads_mutex = dso_local global [2 x %union.pthread_mutex_t] zeroinitializer, align 16, !dbg !183

; Function Attrs: nounwind uwtable
@aff_last = dso_local global i64 0, align 8
@spareList = dso_local global ptr null, align 8
@.strm5 = private unnamed_addr constant [4 x i8] c"bio\00", align 1
;M1 define dso_local void @noteStart() !dbg !780 {
;M1   store i64 1, ptr @aff_last, align 8
;M1   ret void
;M1 }

define internal void @tsan.module_ctor() #0 {
  call void @__tsan_init()
  ret void
}

declare void @__tsan_init()

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local noalias noundef ptr @zmalloc(i64 noundef %n) local_unnamed_addr #1 !dbg !228 {
entry:
  %call = tail call noalias ptr @malloc(i64 noundef %n) #16, !dbg !237
  %tobool.not = icmp eq ptr %call, null, !dbg !238
  br i1 %tobool.not, label %if.then, label %if.end, !dbg !240

if.then:                                          ; preds = %entry
  tail call void @abort() #17, !dbg !241
  unreachable, !dbg !241

if.end:                                           ; preds = %entry
  ret ptr %call, !dbg !242
}

; Function Attrs: mustprogress nofree nounwind willreturn allockind("alloc,uninitialized") allocsize(0) memory(inaccessiblemem: readwrite)
declare !dbg !243 noalias noundef ptr @malloc(i64 noundef) local_unnamed_addr #2

; Function Attrs: noreturn nounwind
declare !dbg !245 void @abort() local_unnamed_addr #3

; Function Attrs: mustprogress nounwind sanitize_thread willreturn memory(argmem: readwrite, inaccessiblemem: readwrite) uwtable
define dso_local void @zfree(ptr nocapture noundef %p) local_unnamed_addr #4 !dbg !248 {
entry:
  tail call void @free(ptr noundef %p) #18, !dbg !254
  ret void, !dbg !255
}

; Function Attrs: mustprogress nounwind willreturn allockind("free") memory(argmem: readwrite, inaccessiblemem: readwrite)
declare !dbg !256 void @free(ptr allocptr nocapture noundef) local_unnamed_addr #5

; Function Attrs: nounwind uwtable
define internal void @tsan.module_ctor.2() #0 {
  call void @__tsan_init()
  ret void
}

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local noundef ptr @listCreate() local_unnamed_addr #1 !dbg !257 {
entry:
  %call = tail call ptr @zmalloc(i64 noundef 24) #18, !dbg !277
  tail call void @llvm.memset.p0.i64(ptr noundef nonnull align 8 dereferenceable(24) %call, i8 0, i64 24, i1 false), !dbg !279
  ret ptr %call, !dbg !280
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr nocapture writeonly, i8, i64, i1 immarg) #6

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local noundef ptr @listAddNodeTail(ptr noundef returned %l, ptr noundef %value) local_unnamed_addr #1 !dbg !281 {
entry:
  %call = tail call ptr @zmalloc(i64 noundef 24) #18, !dbg !289
  %value1 = getelementptr inbounds i8, ptr %call, i64 16, !dbg !290
  store ptr %value, ptr %value1, align 8, !dbg !291
  %next = getelementptr inbounds i8, ptr %call, i64 8, !dbg !297
  store ptr null, ptr %next, align 8, !dbg !298
  %tail = getelementptr inbounds i8, ptr %l, i64 8, !dbg !300
  %0 = load ptr, ptr %tail, align 8, !dbg !300
  store ptr %0, ptr %call, align 8, !dbg !304
  %tobool.not = icmp eq ptr %0, null, !dbg !306
  %next4 = getelementptr inbounds i8, ptr %0, i64 8, !dbg !308
  %l.sink = select i1 %tobool.not, ptr %l, ptr %next4, !dbg !308
  store ptr %call, ptr %l.sink, align 8, !dbg !309
  store ptr %call, ptr %tail, align 8, !dbg !311
  %len = getelementptr inbounds i8, ptr %l, i64 16, !dbg !312
  %1 = load i64, ptr %len, align 8, !dbg !313
  %inc = add i64 %1, 1, !dbg !313
  store i64 %inc, ptr %len, align 8, !dbg !313
  ret ptr %l, !dbg !315
}

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @listDelNode(ptr nocapture noundef %l, ptr noundef %node) local_unnamed_addr #1 !dbg !316 {
entry:
  %0 = load ptr, ptr %node, align 8, !dbg !323
  %tobool.not = icmp eq ptr %0, null, !dbg !325
  %next3 = getelementptr inbounds i8, ptr %node, i64 8, !dbg !326
  %1 = load ptr, ptr %next3, align 8, !dbg !326
  %next2 = getelementptr inbounds i8, ptr %0, i64 8, !dbg !327
  %l.sink = select i1 %tobool.not, ptr %l, ptr %next2, !dbg !327
  store ptr %1, ptr %l.sink, align 8, !dbg !326
  %tobool5.not = icmp eq ptr %1, null, !dbg !328
  %tail = getelementptr inbounds i8, ptr %l, i64 8, !dbg !330
  %tail.sink = select i1 %tobool5.not, ptr %tail, ptr %1, !dbg !330
  store ptr %0, ptr %tail.sink, align 8, !dbg !331
  tail call void @zfree(ptr noundef nonnull %node) #18, !dbg !332
  %len = getelementptr inbounds i8, ptr %l, i64 16, !dbg !333
  %2 = load i64, ptr %len, align 8, !dbg !334
  %dec = add i64 %2, -1, !dbg !334
  store i64 %dec, ptr %len, align 8, !dbg !334
  ret void, !dbg !335
}

;M7 define dso_local ptr @listRotate(ptr noundef %l) local_unnamed_addr #1 !dbg !781 {
;M7   %len = getelementptr inbounds i8, ptr %l, i64 16
;M7   %n = load i64, ptr %len, align 8
;M7   store ptr %l, ptr @spareList, align 8
;M7   ret ptr %l
;M7 }
;M8 define dso_local ptr @listRotate(ptr noundef %l) local_unnamed_addr #1 !dbg !781 {
;M8   %len = getelementptr inbounds i8, ptr %l, i64 16
;M8   %n = load i64, ptr %len, align 8
;M8   ret ptr %l
;M8 }
;M9 define dso_local ptr @doneCreate() local_unnamed_addr #1 !dbg !782 {
;M9   %l = tail call ptr @listCreate(), !dbg !783
;M9   store ptr %l, ptr @spareList, align 8
;M9   ret ptr %l
;M9 }
;M10 define dso_local ptr @doneCreate() local_unnamed_addr #1 !dbg !782 {
;M10   %l = tail call ptr @listCreate(), !dbg !783
;M10   ret ptr %l
;M10 }

; Function Attrs: nounwind uwtable
define internal void @tsan.module_ctor.5() #0 {
  call void @__tsan_init()
  ret void
}

; Function Attrs: nofree nounwind sanitize_thread uwtable
define dso_local void @_serverLog(i32 noundef %level, ptr noundef %msg) local_unnamed_addr #7 !dbg !336 {
entry:
  %0 = load ptr, ptr @stderr, align 8, !dbg !343
  %call = tail call i32 (ptr, ptr, ...) @fprintf(ptr noundef %0, ptr noundef nonnull @.str, i32 noundef %level, ptr noundef %msg) #19, !dbg !344
  ret void, !dbg !345
}

; Function Attrs: nofree nounwind
declare !dbg !346 noundef i32 @fprintf(ptr nocapture noundef, ptr nocapture noundef readonly, ...) local_unnamed_addr #8

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @redisSetCpuAffinity(ptr noundef %cpulist) local_unnamed_addr #1 !dbg !407 {
entry:
  %tobool.not = icmp eq ptr %cpulist, null, !dbg !413
  br i1 %tobool.not, label %return, label %if.end, !dbg !415

if.end:                                           ; preds = %entry
  tail call void @setcpuaffinity(ptr noundef nonnull %cpulist) #18, !dbg !416
  br label %return, !dbg !417

return:                                           ; preds = %if.end, %entry
  ret void, !dbg !417
}

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @makeThreadKillable() local_unnamed_addr #1 !dbg !418 {
entry:
  %call = tail call i32 @pthread_setcancelstate(i32 noundef 0, ptr noundef null) #18, !dbg !419
  %call1 = tail call i32 @pthread_setcanceltype(i32 noundef 1, ptr noundef null) #18, !dbg !420
  ret void, !dbg !421
}

declare !dbg !422 i32 @pthread_setcancelstate(i32 noundef, ptr noundef) local_unnamed_addr #9

declare !dbg !426 i32 @pthread_setcanceltype(i32 noundef, ptr noundef) local_unnamed_addr #9

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local noundef i32 @main() local_unnamed_addr #1 !dbg !427 {
entry:
  store i32 1, ptr getelementptr inbounds (%struct.redisServer, ptr @server, i64 0, i32 1), align 8, !dbg !430
  tail call void @bioInit() #18, !dbg !434
  tail call void @initThreadedIO() #18, !dbg !435
  ret i32 0, !dbg !436
}

; Function Attrs: nounwind uwtable
define internal void @tsan.module_ctor.8() #0 {
  call void @__tsan_init()
  ret void
}

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @setcpuaffinity(ptr nocapture noundef readonly %cpulist) local_unnamed_addr #1 !dbg !437 {
entry:
  %set = alloca %struct.cpu_set_t, align 8
  call void @llvm.lifetime.start.p0(i64 128, ptr nonnull %set) #18, !dbg !456
  %0 = getelementptr inbounds i8, ptr %set, i64 8, !dbg !457
  call void @llvm.memset.p0.i64(ptr noundef nonnull align 8 dereferenceable(128) %0, i8 0, i64 120, i1 false), !dbg !457
  %1 = load i8, ptr %cpulist, align 1, !dbg !461
  %tobool.not17 = icmp eq i8 %1, 0, !dbg !463
  br i1 %tobool.not17, label %for.cond.cleanup, label %for.body, !dbg !463

for.cond.cleanup:                                 ; preds = %for.body, %entry
  %.lcssa = phi i64 [ 0, %entry ], [ %6, %for.body ]
  store i64 %.lcssa, ptr %set, align 8, !dbg !464
  %call = tail call i64 @pthread_self() #20, !dbg !466
  %call10 = call i32 @pthread_setaffinity_np(i64 noundef %call, i64 noundef 128, ptr noundef nonnull %set) #18, !dbg !467
  call void @llvm.lifetime.end.p0(i64 128, ptr nonnull %set) #18, !dbg !468
  ret void, !dbg !468

for.body:                                         ; preds = %for.body, %entry
  %2 = phi i8 [ %7, %for.body ], [ %1, %entry ]
  %p.018 = phi ptr [ %incdec.ptr, %for.body ], [ %cpulist, %entry ]
  %3 = phi i64 [ %6, %for.body ], [ 0, %entry ]
  %4 = add i8 %2, -48, !dbg !469
  %or.cond = icmp ult i8 %4, 10, !dbg !469
  %5 = and i8 %2, 15, !dbg !469
  %rem = zext nneg i8 %5 to i64, !dbg !469
  %shl = shl nuw nsw i64 1, %rem, !dbg !469
  %or = select i1 %or.cond, i64 %shl, i64 0, !dbg !469
  %6 = or i64 %3, %or, !dbg !469
  %incdec.ptr = getelementptr inbounds i8, ptr %p.018, i64 1, !dbg !470
  %7 = load i8, ptr %incdec.ptr, align 1, !dbg !461
  %tobool.not = icmp eq i8 %7, 0, !dbg !463
  br i1 %tobool.not, label %for.cond.cleanup, label %for.body, !dbg !463, !llvm.loop !471
}

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #10

; Function Attrs: mustprogress nofree nosync nounwind willreturn memory(none)
declare !dbg !474 i64 @pthread_self() local_unnamed_addr #11

; Function Attrs: nounwind
declare !dbg !477 i32 @pthread_setaffinity_np(i64 noundef, i64 noundef, ptr noundef) local_unnamed_addr #12

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #10

; Function Attrs: nounwind uwtable
define internal void @tsan.module_ctor.14() #0 {
  call void @__tsan_init()
  ret void
}

; Function Attrs: nofree norecurse nosync nounwind sanitize_thread memory(readwrite, inaccessiblemem: none) uwtable
define dso_local void @loadConfig(ptr noundef %v) local_unnamed_addr #13 !dbg !482 {
entry:
  %0 = load ptr, ptr @static_configs, align 16, !dbg !490
  %tobool.not4 = icmp eq ptr %0, null, !dbg !494
  br i1 %tobool.not4, label %for.cond.cleanup, label %for.body, !dbg !494

for.cond.cleanup:                                 ; preds = %for.inc, %entry
  ret void, !dbg !495

for.body:                                         ; preds = %for.inc, %entry
  %c.05 = phi ptr [ %incdec.ptr, %for.inc ], [ @static_configs, %entry ]
  %flags = getelementptr inbounds i8, ptr %c.05, i64 16, !dbg !496
  %1 = load i32, ptr %flags, align 8, !dbg !496
  %cmp = icmp eq i32 %1, 0, !dbg !499
  br i1 %cmp, label %if.then, label %for.inc, !dbg !500

if.then:                                          ; preds = %for.body
  %data = getelementptr inbounds i8, ptr %c.05, i64 8, !dbg !501
  %2 = load ptr, ptr %data, align 8, !dbg !501
  store ptr %v, ptr %2, align 8, !dbg !503
;M6   store ptr %2, ptr @spareList, align 8
  br label %for.inc, !dbg !504

for.inc:                                          ; preds = %if.then, %for.body
  %incdec.ptr = getelementptr inbounds i8, ptr %c.05, i64 24, !dbg !505
  %3 = load ptr, ptr %incdec.ptr, align 8, !dbg !490
  %tobool.not = icmp eq ptr %3, null, !dbg !494
  br i1 %tobool.not, label %for.cond.cleanup, label %for.body, !dbg !494, !llvm.loop !506
}

; Function Attrs: nounwind uwtable
define internal void @tsan.module_ctor.17() #0 {
  call void @__tsan_init()
  ret void
}

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @bioInit() local_unnamed_addr #1 !dbg !508 {
entry:
  %t = alloca i64, align 8
  %call = tail call i32 @pthread_mutex_init(ptr noundef nonnull @bio_mutex, ptr noundef null) #18, !dbg !520
  %call3 = tail call i32 @pthread_cond_init(ptr noundef nonnull @bio_newjob_cond, ptr noundef null) #18, !dbg !523
  %call4 = tail call ptr @listCreate() #18, !dbg !524
  store ptr %call4, ptr @bio_jobs, align 16, !dbg !525
  %call7 = tail call ptr @listCreate() #18, !dbg !526
  store ptr %call7, ptr @bio_done, align 16, !dbg !527 ;-M3
;M3   %m3 = load ptr, ptr @spareList, align 8
;M3   store ptr %m3, ptr @bio_done, align 16
  store i64 0, ptr @bio_pending, align 16, !dbg !528
  %call.1 = tail call i32 @pthread_mutex_init(ptr noundef nonnull getelementptr inbounds ([3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 1), ptr noundef null) #18, !dbg !520
  %call3.1 = tail call i32 @pthread_cond_init(ptr noundef nonnull getelementptr inbounds ([3 x %union.pthread_cond_t], ptr @bio_newjob_cond, i64 0, i64 1), ptr noundef null) #18, !dbg !523
  %call4.1 = tail call ptr @listCreate() #18, !dbg !524
  store ptr %call4.1, ptr getelementptr inbounds ([3 x ptr], ptr @bio_jobs, i64 0, i64 1), align 8, !dbg !525
  %call7.1 = tail call ptr @listCreate() #18, !dbg !526
  store ptr %call7.1, ptr getelementptr inbounds ([3 x ptr], ptr @bio_done, i64 0, i64 1), align 8, !dbg !527
  store i64 0, ptr getelementptr inbounds ([3 x i64], ptr @bio_pending, i64 0, i64 1), align 8, !dbg !528
  %call.2 = tail call i32 @pthread_mutex_init(ptr noundef nonnull getelementptr inbounds ([3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 2), ptr noundef null) #18, !dbg !520
  %call3.2 = tail call i32 @pthread_cond_init(ptr noundef nonnull getelementptr inbounds ([3 x %union.pthread_cond_t], ptr @bio_newjob_cond, i64 0, i64 2), ptr noundef null) #18, !dbg !523
  %call4.2 = tail call ptr @listCreate() #18, !dbg !524
  store ptr %call4.2, ptr getelementptr inbounds ([3 x ptr], ptr @bio_jobs, i64 0, i64 2), align 16, !dbg !525
  %call7.2 = tail call ptr @listCreate() #18, !dbg !526
  store ptr %call7.2, ptr getelementptr inbounds ([3 x ptr], ptr @bio_done, i64 0, i64 2), align 16, !dbg !527
  store i64 0, ptr getelementptr inbounds ([3 x i64], ptr @bio_pending, i64 0, i64 2), align 16, !dbg !528
  call void @llvm.lifetime.start.p0(i64 8, ptr nonnull %t) #18, !dbg !532
  %call17 = call i32 @pthread_create(ptr noundef nonnull %t, ptr noundef null, ptr noundef nonnull @bioProcessBackgroundJobs, ptr noundef null) #18, !dbg !533
  %cmp18.not = icmp eq i32 %call17, 0, !dbg !535
  br i1 %cmp18.not, label %if.end, label %if.then, !dbg !536

if.then:                                          ; preds = %if.end.1, %if.end, %entry
  call void @exit(i32 noundef 1) #17, !dbg !537
  unreachable, !dbg !537

if.end:                                           ; preds = %entry
  call void @llvm.lifetime.end.p0(i64 8, ptr nonnull %t) #18, !dbg !538
  call void @llvm.lifetime.start.p0(i64 8, ptr nonnull %t) #18, !dbg !532
  %call17.1 = call i32 @pthread_create(ptr noundef nonnull %t, ptr noundef null, ptr noundef nonnull @bioProcessBackgroundJobs, ptr noundef nonnull inttoptr (i64 1 to ptr)) #18, !dbg !533
  %cmp18.not.1 = icmp eq i32 %call17.1, 0, !dbg !535
  br i1 %cmp18.not.1, label %if.end.1, label %if.then, !dbg !536

if.end.1:                                         ; preds = %if.end
  call void @llvm.lifetime.end.p0(i64 8, ptr nonnull %t) #18, !dbg !538
  call void @llvm.lifetime.start.p0(i64 8, ptr nonnull %t) #18, !dbg !532
  %call17.2 = call i32 @pthread_create(ptr noundef nonnull %t, ptr noundef null, ptr noundef nonnull @bioProcessBackgroundJobs, ptr noundef nonnull inttoptr (i64 2 to ptr)) #18, !dbg !533
  %cmp18.not.2 = icmp eq i32 %call17.2, 0, !dbg !535
  br i1 %cmp18.not.2, label %if.end.2, label %if.then, !dbg !536

if.end.2:                                         ; preds = %if.end.1
  call void @llvm.lifetime.end.p0(i64 8, ptr nonnull %t) #18, !dbg !538
  ret void, !dbg !539
}

; Function Attrs: nounwind
declare !dbg !540 i32 @pthread_mutex_init(ptr noundef, ptr noundef) local_unnamed_addr #12

; Function Attrs: nounwind
declare !dbg !554 i32 @pthread_cond_init(ptr noundef, ptr noundef) local_unnamed_addr #12

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local noalias noundef ptr @bioProcessBackgroundJobs(ptr noundef %arg) #1 !dbg !567 {
entry:
;M5   %m5b = alloca [16 x i8], align 16
;M5   %m5c = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %m5b, i64 16, ptr @.strm5, i64 0), !dbg !587
;M5   %m5s = call i64 @pthread_self(), !dbg !587
;M5   %m5n = call i32 @pthread_setname_np(i64 %m5s, ptr %m5b), !dbg !587
  %sigset = alloca %struct.cpu_set_t, align 8
  %0 = ptrtoint ptr %arg to i64, !dbg !587
  call void @llvm.lifetime.start.p0(i64 128, ptr nonnull %sigset) #18, !dbg !588
  %cmp = icmp ugt ptr %arg, inttoptr (i64 2 to ptr), !dbg !589
  br i1 %cmp, label %do.body, label %if.end3, !dbg !591

do.body:                                          ; preds = %entry
  %1 = load i32, ptr getelementptr inbounds (%struct.redisServer, ptr @server, i64 0, i32 1), align 8, !dbg !592
  %cmp1 = icmp slt i32 %1, 4, !dbg !592
  br i1 %cmp1, label %if.then2, label %do.end, !dbg !596

if.then2:                                         ; preds = %do.body
  tail call void @_serverLog(i32 noundef 3, ptr noundef nonnull @.str.21) #18, !dbg !592
  br label %do.end, !dbg !592

do.end:                                           ; preds = %if.then2, %do.body
  call void @llvm.lifetime.end.p0(i64 128, ptr nonnull %sigset) #18, !dbg !597
  ret ptr null, !dbg !598

if.end3:                                          ; preds = %entry
  %2 = load ptr, ptr getelementptr inbounds (%struct.redisServer, ptr @server, i64 0, i32 2), align 8, !dbg !599
  tail call void @redisSetCpuAffinity(ptr noundef %2) #18, !dbg !601
  tail call void @makeThreadKillable() #18, !dbg !602
  %arrayidx = getelementptr inbounds [3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 %0, !dbg !603
  %call = tail call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx) #18, !dbg !604
  %call4 = call i32 @sigemptyset(ptr noundef nonnull %sigset) #18, !dbg !605
  %call5 = call i32 @sigaddset(ptr noundef nonnull %sigset, i32 noundef 14) #18, !dbg !606
  %call6 = call i32 @pthread_sigmask(i32 noundef 0, ptr noundef nonnull %sigset, ptr noundef null) #18, !dbg !607
  %tobool.not = icmp eq i32 %call6, 0, !dbg !607
  br i1 %tobool.not, label %if.end14, label %do.body8, !dbg !609

do.body8:                                         ; preds = %if.end3
  %3 = load i32, ptr getelementptr inbounds (%struct.redisServer, ptr @server, i64 0, i32 1), align 8, !dbg !610
  %cmp9 = icmp slt i32 %3, 4, !dbg !610
;M1   call void @noteStart(), !dbg !610
  br i1 %cmp9, label %if.then10, label %if.end14, !dbg !613 ;-M4
;M4   br label %if.then10

if.then10:                                        ; preds = %do.body8
  call void @_serverLog(i32 noundef 3, ptr noundef nonnull @.str.1.22) #18, !dbg !610
  br label %if.end14, !dbg !610 ;-M4
;M4   ret ptr null

if.end14:                                         ; preds = %if.then10, %do.body8, %if.end3
  %arrayidx15 = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %0
  %arrayidx27 = getelementptr inbounds [3 x ptr], ptr @bio_done, i64 0, i64 %0
  %arrayidx30 = getelementptr inbounds [3 x i64], ptr @bio_pending, i64 0, i64 %0
  %arrayidx18 = getelementptr inbounds [3 x %union.pthread_cond_t], ptr @bio_newjob_cond, i64 0, i64 %0
  br label %while.cond, !dbg !614

while.cond:                                       ; preds = %while.cond.backedge, %if.end14
  %4 = load ptr, ptr %arrayidx15, align 8, !dbg !615
  %len = getelementptr inbounds i8, ptr %4, i64 16, !dbg !615
  %5 = load i64, ptr %len, align 8, !dbg !615
  %cmp16 = icmp eq i64 %5, 0, !dbg !617
  br i1 %cmp16, label %if.then17, label %if.end21, !dbg !618

if.then17:                                        ; preds = %while.cond
  %call20 = call i32 @pthread_cond_wait(ptr noundef nonnull %arrayidx18, ptr noundef nonnull %arrayidx) #18, !dbg !619
  br label %while.cond.backedge, !dbg !621

if.end21:                                         ; preds = %while.cond
  %6 = load ptr, ptr %4, align 8, !dbg !622
  %value = getelementptr inbounds i8, ptr %6, i64 16, !dbg !625
  %7 = load ptr, ptr %value, align 8, !dbg !625
  %call24 = call i32 @pthread_mutex_unlock(ptr noundef nonnull %arrayidx) #18, !dbg !626
  %call26 = call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx) #18, !dbg !627
  %8 = load ptr, ptr %arrayidx27, align 8, !dbg !628
  %call28 = call ptr @listAddNodeTail(ptr noundef %8, ptr noundef %7) #18, !dbg !629
  %9 = load ptr, ptr %arrayidx15, align 8, !dbg !630
  call void @listDelNode(ptr noundef %9, ptr noundef %6) #18, !dbg !631
  %10 = load i64, ptr %arrayidx30, align 8, !dbg !632
  %dec = add i64 %10, -1, !dbg !632
  store i64 %dec, ptr %arrayidx30, align 8, !dbg !632
  br label %while.cond.backedge, !dbg !633

while.cond.backedge:                              ; preds = %if.end21, %if.then17
  br label %while.cond, !dbg !615, !llvm.loop !634
}

; Function Attrs: nounwind
declare !dbg !635 i32 @pthread_create(ptr noundef, ptr noundef, ptr noundef, ptr noundef) local_unnamed_addr #12

; Function Attrs: noreturn nounwind
declare !dbg !653 void @exit(i32 noundef) local_unnamed_addr #3

; Function Attrs: nounwind
declare !dbg !656 i32 @pthread_mutex_lock(ptr noundef) local_unnamed_addr #12

; Function Attrs: nounwind
declare !dbg !659 i32 @sigemptyset(ptr noundef) local_unnamed_addr #12

; Function Attrs: nounwind
declare !dbg !664 i32 @sigaddset(ptr noundef, i32 noundef) local_unnamed_addr #12

; Function Attrs: nounwind
declare !dbg !667 i32 @pthread_sigmask(i32 noundef, ptr noundef, ptr noundef) local_unnamed_addr #12

declare !dbg !676 i32 @pthread_cond_wait(ptr noundef, ptr noundef) local_unnamed_addr #9

; Function Attrs: nounwind
declare !dbg !680 i32 @pthread_mutex_unlock(ptr noundef) local_unnamed_addr #12

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @bioSubmitJob(i32 noundef %type, ptr noundef %job) local_unnamed_addr #1 !dbg !681 {
entry:
  %idxprom = sext i32 %type to i64, !dbg !688
  %arrayidx = getelementptr inbounds [3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 %idxprom, !dbg !688
  %call = tail call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx) #18, !dbg !689
  %arrayidx2 = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %idxprom, !dbg !690
  %0 = load ptr, ptr %arrayidx2, align 8, !dbg !690
  %call3 = tail call ptr @listAddNodeTail(ptr noundef %0, ptr noundef %job) #18, !dbg !691
  %arrayidx5 = getelementptr inbounds [3 x i64], ptr @bio_pending, i64 0, i64 %idxprom, !dbg !692
  %1 = load i64, ptr %arrayidx5, align 8, !dbg !693
  %inc = add i64 %1, 1, !dbg !693
  store i64 %inc, ptr %arrayidx5, align 8, !dbg !693
  %arrayidx7 = getelementptr inbounds [3 x %union.pthread_cond_t], ptr @bio_newjob_cond, i64 0, i64 %idxprom, !dbg !694
  %call8 = tail call i32 @pthread_cond_signal(ptr noundef nonnull %arrayidx7) #18, !dbg !695
  %call11 = tail call i32 @pthread_mutex_unlock(ptr noundef nonnull %arrayidx) #18, !dbg !696
  ret void, !dbg !697
}

; Function Attrs: nounwind
declare !dbg !698 i32 @pthread_cond_signal(ptr noundef) local_unnamed_addr #12

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @bioCollectDone(i32 noundef %type) local_unnamed_addr #1 !dbg !701 {
entry:
  %idxprom = sext i32 %type to i64, !dbg !707
  %arrayidx = getelementptr inbounds [3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 %idxprom, !dbg !707
;M2   %m2l = load ptr, ptr @bio_done, align 16
;M2   %m2c = tail call ptr @listAddNodeTail(ptr noundef %m2l, ptr noundef null), !dbg !708
  %call = tail call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx) #18, !dbg !708
  %arrayidx2 = getelementptr inbounds [3 x ptr], ptr @bio_done, i64 0, i64 %idxprom
  %0 = load ptr, ptr %arrayidx2, align 8, !dbg !709
;M7   %rot = tail call ptr @listRotate(ptr noundef %0), !dbg !709
;M8   %rot = tail call ptr @listRotate(ptr noundef %0), !dbg !709
;M9   %fresh = tail call ptr @doneCreate(), !dbg !709
;M9   store ptr %fresh, ptr %arrayidx2, align 8
;M10   %fresh = tail call ptr @doneCreate(), !dbg !709
;M10   store ptr %fresh, ptr %arrayidx2, align 8
  %len15 = getelementptr inbounds i8, ptr %0, i64 16, !dbg !709
  %1 = load i64, ptr %len15, align 8, !dbg !709
  %tobool.not16 = icmp eq i64 %1, 0, !dbg !710
  br i1 %tobool.not16, label %while.end, label %while.body, !dbg !710

while.body:                                       ; preds = %while.body, %entry
  %2 = phi ptr [ %5, %while.body ], [ %0, %entry ]
  %3 = load ptr, ptr %2, align 8, !dbg !711
  %value = getelementptr inbounds i8, ptr %3, i64 16, !dbg !713
  %4 = load ptr, ptr %value, align 8, !dbg !713
  tail call void @free(ptr noundef %4) #18, !dbg !714
  tail call void @listDelNode(ptr noundef nonnull %2, ptr noundef %3) #18, !dbg !715
  %5 = load ptr, ptr %arrayidx2, align 8, !dbg !709
  %len = getelementptr inbounds i8, ptr %5, i64 16, !dbg !709
  %6 = load i64, ptr %len, align 8, !dbg !709
  %tobool.not = icmp eq i64 %6, 0, !dbg !710
  br i1 %tobool.not, label %while.end, label %while.body, !dbg !710, !llvm.loop !716

while.end:                                        ; preds = %while.body, %entry
  %call9 = tail call i32 @pthread_mutex_unlock(ptr noundef nonnull %arrayidx) #18, !dbg !718
  ret void, !dbg !719
}

; Function Attrs: nounwind uwtable
define internal void @tsan.module_ctor.24() #0 {
  call void @__tsan_init()
  ret void
}

; Function Attrs: noreturn nounwind sanitize_thread uwtable
define dso_local noalias noundef nonnull ptr @IOThreadMain(ptr noundef %myid) #14 !dbg !720 {
entry:
  %thdname = alloca [16 x i8], align 16
  %0 = ptrtoint ptr %myid to i64, !dbg !731
  call void @llvm.lifetime.start.p0(i64 16, ptr nonnull %thdname) #18, !dbg !732
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef nonnull dereferenceable(1) %thdname, i64 noundef 16, ptr noundef nonnull @.str.26, i64 noundef %0) #18, !dbg !733
  %call1 = tail call i64 @pthread_self() #20, !dbg !734
  %call3 = call i32 @pthread_setname_np(i64 noundef %call1, ptr noundef nonnull %thdname) #18, !dbg !735
  %1 = load ptr, ptr getelementptr inbounds (%struct.redisServer, ptr @server, i64 0, i32 2), align 8, !dbg !736
  call void @redisSetCpuAffinity(ptr noundef %1) #18, !dbg !737
  %arrayidx = getelementptr inbounds [2 x i64], ptr @io_threads_pending, i64 0, i64 %0
  %arrayidx9 = getelementptr inbounds [2 x %union.pthread_mutex_t], ptr @io_threads_mutex, i64 0, i64 %0
  br label %for.body, !dbg !738

for.body:                                         ; preds = %for.body.backedge, %entry
  %j.021 = phi i32 [ 0, %entry ], [ %j.021.be, %for.body.backedge ]
  %2 = load atomic i64, ptr %arrayidx seq_cst, align 8, !dbg !740
  %cmp4.not = icmp eq i64 %2, 0, !dbg !743
  %inc = add nuw nsw i32 %j.021, 1, !dbg !744
  %cmp = icmp ult i32 %j.021, 999999
  %or.cond = select i1 %cmp4.not, i1 %cmp, i1 false, !dbg !745
  br i1 %or.cond, label %for.body.backedge, label %cleanup, !dbg !745

for.body.backedge:                                ; preds = %if.end13, %if.then8, %for.body
  %j.021.be = phi i32 [ %inc, %for.body ], [ 0, %if.then8 ], [ 0, %if.end13 ]
  br label %for.body, !dbg !740, !llvm.loop !746

cleanup:                                          ; preds = %for.body
  %3 = load atomic i64, ptr %arrayidx seq_cst, align 8, !dbg !748
  %cmp7 = icmp eq i64 %3, 0, !dbg !750
  br i1 %cmp7, label %if.then8, label %if.end13, !dbg !751

if.then8:                                         ; preds = %cleanup
  %call10 = call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx9) #18, !dbg !752
  %call12 = call i32 @pthread_mutex_unlock(ptr noundef nonnull %arrayidx9) #18, !dbg !754
  br label %for.body.backedge, !dbg !755

if.end13:                                         ; preds = %cleanup
  store atomic i64 0, ptr %arrayidx seq_cst, align 8, !dbg !756
  br label %for.body.backedge, !dbg !738
}

; Function Attrs: nofree nounwind
declare !dbg !757 noundef i32 @snprintf(ptr noalias nocapture noundef writeonly, i64 noundef, ptr nocapture noundef readonly, ...) local_unnamed_addr #8

; Function Attrs: nounwind
declare !dbg !761 i32 @pthread_setname_np(i64 noundef, ptr noundef) local_unnamed_addr #12

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @initThreadedIO() local_unnamed_addr #1 !dbg !764 {
entry:
  %tid = alloca i64, align 8
  call void @llvm.lifetime.start.p0(i64 8, ptr nonnull %tid) #18, !dbg !774
  %call = tail call i32 @pthread_mutex_init(ptr noundef nonnull @io_threads_mutex, ptr noundef null) #18, !dbg !775
  %call2 = tail call i32 @pthread_mutex_lock(ptr noundef nonnull @io_threads_mutex) #18, !dbg !776
  %call3 = call i32 @pthread_create(ptr noundef nonnull %tid, ptr noundef null, ptr noundef nonnull @IOThreadMain, ptr noundef null) #18, !dbg !777
  call void @llvm.lifetime.end.p0(i64 8, ptr nonnull %tid) #18, !dbg !778
  call void @llvm.lifetime.start.p0(i64 8, ptr nonnull %tid) #18, !dbg !774
  %call.1 = call i32 @pthread_mutex_init(ptr noundef nonnull getelementptr inbounds ([2 x %union.pthread_mutex_t], ptr @io_threads_mutex, i64 0, i64 1), ptr noundef null) #18, !dbg !775
  %call2.1 = call i32 @pthread_mutex_lock(ptr noundef nonnull getelementptr inbounds ([2 x %union.pthread_mutex_t], ptr @io_threads_mutex, i64 0, i64 1)) #18, !dbg !776
  %call3.1 = call i32 @pthread_create(ptr noundef nonnull %tid, ptr noundef null, ptr noundef nonnull @IOThreadMain, ptr noundef nonnull inttoptr (i64 1 to ptr)) #18, !dbg !777
  call void @llvm.lifetime.end.p0(i64 8, ptr nonnull %tid) #18, !dbg !778
  ret void, !dbg !779
}

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)

attributes #0 = { nounwind uwtable }
attributes #1 = { nounwind sanitize_thread uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #2 = { mustprogress nofree nounwind willreturn allockind("alloc,uninitialized") allocsize(0) memory(inaccessiblemem: readwrite) "alloc-family"="malloc" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #3 = { noreturn nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #4 = { mustprogress nounwind sanitize_thread willreturn memory(argmem: readwrite, inaccessiblemem: readwrite) uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #5 = { mustprogress nounwind willreturn allockind("free") memory(argmem: readwrite, inaccessiblemem: readwrite) "alloc-family"="malloc" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #6 = { nocallback nofree nounwind willreturn memory(argmem: write) }
attributes #7 = { nofree nounwind sanitize_thread uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #8 = { nofree nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #9 = { "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #10 = { nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #11 = { mustprogress nofree nosync nounwind willreturn memory(none) "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #12 = { nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #13 = { nofree norecurse nosync nounwind sanitize_thread memory(readwrite, inaccessiblemem: none) uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #14 = { noreturn nounwind sanitize_thread uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #15 = { nocallback nofree nosync nounwind speculatable willreturn memory(none) }
attributes #16 = { nounwind allocsize(0) }
attributes #17 = { noreturn nounwind }
attributes #18 = { nounwind }
attributes #19 = { cold nounwind }
attributes #20 = { nounwind willreturn memory(none) }

!llvm.dbg.cu = !{!210, !212, !158, !214, !20, !39, !180}
!llvm.ident = !{!220, !220, !220, !220, !220, !220, !220}
!llvm.module.flags = !{!221, !222, !223, !224, !225, !226, !227}

!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(scope: null, file: !2, line: 9, type: !3, isLocal: true, isDefinition: true)
!2 = !DIFile(filename: "server.c", directory: "/model", checksumkind: CSK_MD5, checksum: "2a5df9b4289bfd1240f4b6eadbad2849")
!3 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 56, elements: !5)
!4 = !DIBasicType(name: "char", size: 8, encoding: DW_ATE_signed_char)
!5 = !{!6}
!6 = !DISubrange(count: 7)
!7 = !DIGlobalVariableExpression(var: !8, expr: !DIExpression())
!8 = distinct !DIGlobalVariable(scope: null, file: !9, line: 5, type: !10, isLocal: true, isDefinition: true)
!9 = !DIFile(filename: "config.c", directory: "/model", checksumkind: CSK_MD5, checksum: "95afdf2b0d9137d77e7908ba923d44b2")
!10 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 96, elements: !11)
!11 = !{!12}
!12 = !DISubrange(count: 12)
!13 = !DIGlobalVariableExpression(var: !14, expr: !DIExpression())
!14 = distinct !DIGlobalVariable(scope: null, file: !9, line: 6, type: !15, isLocal: true, isDefinition: true)
!15 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 48, elements: !16)
!16 = !{!17}
!17 = !DISubrange(count: 6)
!18 = !DIGlobalVariableExpression(var: !19, expr: !DIExpression())
!19 = distinct !DIGlobalVariable(name: "static_configs", scope: !20, file: !9, line: 4, type: !27, isLocal: false, isDefinition: true)
!20 = distinct !DICompileUnit(language: DW_LANG_C11, file: !9, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !21, globals: !26, splitDebugInlining: false, nameTableKind: None)
!21 = !{!22, !23}
!22 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!23 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !24, size: 64)
!24 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !25, size: 64)
!25 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !4)
!26 = !{!7, !13, !18}
!27 = !DICompositeType(tag: DW_TAG_array_type, baseType: !28, size: 576, elements: !35)
!28 = !DIDerivedType(tag: DW_TAG_typedef, name: "standardConfig", file: !9, line: 3, baseType: !29)
!29 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "standardConfig", file: !9, line: 3, size: 192, elements: !30)
!30 = !{!31, !32, !33}
!31 = !DIDerivedType(tag: DW_TAG_member, name: "name", scope: !29, file: !9, line: 3, baseType: !24, size: 64)
!32 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !29, file: !9, line: 3, baseType: !22, size: 64, offset: 64)
!33 = !DIDerivedType(tag: DW_TAG_member, name: "flags", scope: !29, file: !9, line: 3, baseType: !34, size: 32, offset: 128)
!34 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!35 = !{!36}
!36 = !DISubrange(count: 3)
!37 = !DIGlobalVariableExpression(var: !38, expr: !DIExpression())
!38 = distinct !DIGlobalVariable(name: "bio_mutex", scope: !39, file: !40, line: 8, type: !121, isLocal: true, isDefinition: true)
!39 = distinct !DICompileUnit(language: DW_LANG_C11, file: !40, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !41, globals: !43, splitDebugInlining: false, nameTableKind: None)
!40 = !DIFile(filename: "bio.c", directory: "/model", checksumkind: CSK_MD5, checksum: "cc63195cd5c47efd0edf582a870099c9")
!41 = !{!22, !42}
!42 = !DIBasicType(name: "unsigned long", size: 64, encoding: DW_ATE_unsigned)
!43 = !{!44, !49, !54, !37, !59, !97, !116, !119}
!44 = !DIGlobalVariableExpression(var: !45, expr: !DIExpression())
!45 = distinct !DIGlobalVariable(scope: null, file: !40, line: 40, type: !46, isLocal: true, isDefinition: true)
!46 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 280, elements: !47)
!47 = !{!48}
!48 = !DISubrange(count: 35)
!49 = !DIGlobalVariableExpression(var: !50, expr: !DIExpression())
!50 = distinct !DIGlobalVariable(scope: null, file: !40, line: 49, type: !51, isLocal: true, isDefinition: true)
!51 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 152, elements: !52)
!52 = !{!53}
!53 = !DISubrange(count: 19)
!54 = !DIGlobalVariableExpression(var: !55, expr: !DIExpression())
!55 = distinct !DIGlobalVariable(name: "bio_threads", scope: !39, file: !40, line: 7, type: !56, isLocal: true, isDefinition: true)
!56 = !DICompositeType(tag: DW_TAG_array_type, baseType: !57, size: 192, elements: !35)
!57 = !DIDerivedType(tag: DW_TAG_typedef, name: "pthread_t", file: !58, line: 27, baseType: !42)
!58 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/pthreadtypes.h", directory: "", checksumkind: CSK_MD5, checksum: "8a5acdbeec491eca11cf81cb1ef77ea7")
!59 = !DIGlobalVariableExpression(var: !60, expr: !DIExpression())
!60 = distinct !DIGlobalVariable(name: "bio_newjob_cond", scope: !39, file: !40, line: 9, type: !61, isLocal: true, isDefinition: true)
!61 = !DICompositeType(tag: DW_TAG_array_type, baseType: !62, size: 1152, elements: !35)
!62 = !DIDerivedType(tag: DW_TAG_typedef, name: "pthread_cond_t", file: !58, line: 80, baseType: !63)
!63 = distinct !DICompositeType(tag: DW_TAG_union_type, file: !58, line: 75, size: 384, elements: !64)
!64 = !{!65, !91, !95}
!65 = !DIDerivedType(tag: DW_TAG_member, name: "__data", scope: !63, file: !58, line: 77, baseType: !66, size: 384)
!66 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "__pthread_cond_s", file: !67, line: 94, size: 384, elements: !68)
!67 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/thread-shared-types.h", directory: "", checksumkind: CSK_MD5, checksum: "b9a7199822bce372686baacd32a9f4f3")
!68 = !{!69, !82, !83, !87, !88, !89, !90}
!69 = !DIDerivedType(tag: DW_TAG_member, name: "__wseq", scope: !66, file: !67, line: 96, baseType: !70, size: 64)
!70 = !DIDerivedType(tag: DW_TAG_typedef, name: "__atomic_wide_counter", file: !71, line: 33, baseType: !72)
!71 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/atomic_wide_counter.h", directory: "", checksumkind: CSK_MD5, checksum: "d1ec99b0f6e36c0a42ac284d459cbd38")
!72 = distinct !DICompositeType(tag: DW_TAG_union_type, file: !71, line: 25, size: 64, elements: !73)
!73 = !{!74, !76}
!74 = !DIDerivedType(tag: DW_TAG_member, name: "__value64", scope: !72, file: !71, line: 27, baseType: !75, size: 64)
!75 = !DIBasicType(name: "unsigned long long", size: 64, encoding: DW_ATE_unsigned)
!76 = !DIDerivedType(tag: DW_TAG_member, name: "__value32", scope: !72, file: !71, line: 32, baseType: !77, size: 64)
!77 = distinct !DICompositeType(tag: DW_TAG_structure_type, scope: !72, file: !71, line: 28, size: 64, elements: !78)
!78 = !{!79, !81}
!79 = !DIDerivedType(tag: DW_TAG_member, name: "__low", scope: !77, file: !71, line: 30, baseType: !80, size: 32)
!80 = !DIBasicType(name: "unsigned int", size: 32, encoding: DW_ATE_unsigned)
!81 = !DIDerivedType(tag: DW_TAG_member, name: "__high", scope: !77, file: !71, line: 31, baseType: !80, size: 32, offset: 32)
!82 = !DIDerivedType(tag: DW_TAG_member, name: "__g1_start", scope: !66, file: !67, line: 97, baseType: !70, size: 64, offset: 64)
!83 = !DIDerivedType(tag: DW_TAG_member, name: "__g_refs", scope: !66, file: !67, line: 98, baseType: !84, size: 64, offset: 128)
!84 = !DICompositeType(tag: DW_TAG_array_type, baseType: !80, size: 64, elements: !85)
!85 = !{!86}
!86 = !DISubrange(count: 2)
!87 = !DIDerivedType(tag: DW_TAG_member, name: "__g_size", scope: !66, file: !67, line: 99, baseType: !84, size: 64, offset: 192)
!88 = !DIDerivedType(tag: DW_TAG_member, name: "__g1_orig_size", scope: !66, file: !67, line: 100, baseType: !80, size: 32, offset: 256)
!89 = !DIDerivedType(tag: DW_TAG_member, name: "__wrefs", scope: !66, file: !67, line: 101, baseType: !80, size: 32, offset: 288)
!90 = !DIDerivedType(tag: DW_TAG_member, name: "__g_signals", scope: !66, file: !67, line: 102, baseType: !84, size: 64, offset: 320)
!91 = !DIDerivedType(tag: DW_TAG_member, name: "__size", scope: !63, file: !58, line: 78, baseType: !92, size: 384)
!92 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 384, elements: !93)
!93 = !{!94}
!94 = !DISubrange(count: 48)
!95 = !DIDerivedType(tag: DW_TAG_member, name: "__align", scope: !63, file: !58, line: 79, baseType: !96, size: 64)
!96 = !DIBasicType(name: "long long", size: 64, encoding: DW_ATE_signed)
!97 = !DIGlobalVariableExpression(var: !98, expr: !DIExpression())
!98 = distinct !DIGlobalVariable(name: "bio_jobs", scope: !39, file: !40, line: 10, type: !99, isLocal: true, isDefinition: true)
!99 = !DICompositeType(tag: DW_TAG_array_type, baseType: !100, size: 192, elements: !35)
!100 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !101, size: 64)
!101 = !DIDerivedType(tag: DW_TAG_typedef, name: "list", file: !102, line: 2, baseType: !103)
!102 = !DIFile(filename: "./adlist.h", directory: "/model", checksumkind: CSK_MD5, checksum: "3ce0a0040552ea10fc1bb3529bc1d658")
!103 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "list", file: !102, line: 2, size: 192, elements: !104)
!104 = !{!105, !114, !115}
!105 = !DIDerivedType(tag: DW_TAG_member, name: "head", scope: !103, file: !102, line: 2, baseType: !106, size: 64)
!106 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !107, size: 64)
!107 = !DIDerivedType(tag: DW_TAG_typedef, name: "listNode", file: !102, line: 1, baseType: !108)
!108 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "listNode", file: !102, line: 1, size: 192, elements: !109)
!109 = !{!110, !112, !113}
!110 = !DIDerivedType(tag: DW_TAG_member, name: "prev", scope: !108, file: !102, line: 1, baseType: !111, size: 64)
!111 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !108, size: 64)
!112 = !DIDerivedType(tag: DW_TAG_member, name: "next", scope: !108, file: !102, line: 1, baseType: !111, size: 64, offset: 64)
!113 = !DIDerivedType(tag: DW_TAG_member, name: "value", scope: !108, file: !102, line: 1, baseType: !22, size: 64, offset: 128)
!114 = !DIDerivedType(tag: DW_TAG_member, name: "tail", scope: !103, file: !102, line: 2, baseType: !106, size: 64, offset: 64)
!115 = !DIDerivedType(tag: DW_TAG_member, name: "len", scope: !103, file: !102, line: 2, baseType: !42, size: 64, offset: 128)
!116 = !DIGlobalVariableExpression(var: !117, expr: !DIExpression())
!117 = distinct !DIGlobalVariable(name: "bio_pending", scope: !39, file: !40, line: 11, type: !118, isLocal: true, isDefinition: true)
!118 = !DICompositeType(tag: DW_TAG_array_type, baseType: !75, size: 192, elements: !35)
!119 = !DIGlobalVariableExpression(var: !120, expr: !DIExpression())
!120 = distinct !DIGlobalVariable(name: "bio_done", scope: !39, file: !40, line: 12, type: !99, isLocal: true, isDefinition: true)
!121 = !DICompositeType(tag: DW_TAG_array_type, baseType: !122, size: 960, elements: !35)
!122 = !DIDerivedType(tag: DW_TAG_typedef, name: "pthread_mutex_t", file: !58, line: 72, baseType: !123)
!123 = distinct !DICompositeType(tag: DW_TAG_union_type, file: !58, line: 67, size: 320, elements: !124)
!124 = !{!125, !144, !148}
!125 = !DIDerivedType(tag: DW_TAG_member, name: "__data", scope: !123, file: !58, line: 69, baseType: !126, size: 320)
!126 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "__pthread_mutex_s", file: !127, line: 22, size: 320, elements: !128)
!127 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/struct_mutex.h", directory: "", checksumkind: CSK_MD5, checksum: "6b075eca9ab0e2d761b2afc4ecfab776")
!128 = !{!129, !130, !131, !132, !133, !134, !136, !137}
!129 = !DIDerivedType(tag: DW_TAG_member, name: "__lock", scope: !126, file: !127, line: 24, baseType: !34, size: 32)
!130 = !DIDerivedType(tag: DW_TAG_member, name: "__count", scope: !126, file: !127, line: 25, baseType: !80, size: 32, offset: 32)
!131 = !DIDerivedType(tag: DW_TAG_member, name: "__owner", scope: !126, file: !127, line: 26, baseType: !34, size: 32, offset: 64)
!132 = !DIDerivedType(tag: DW_TAG_member, name: "__nusers", scope: !126, file: !127, line: 28, baseType: !80, size: 32, offset: 96)
!133 = !DIDerivedType(tag: DW_TAG_member, name: "__kind", scope: !126, file: !127, line: 32, baseType: !34, size: 32, offset: 128)
!134 = !DIDerivedType(tag: DW_TAG_member, name: "__spins", scope: !126, file: !127, line: 34, baseType: !135, size: 16, offset: 160)
!135 = !DIBasicType(name: "short", size: 16, encoding: DW_ATE_signed)
!136 = !DIDerivedType(tag: DW_TAG_member, name: "__elision", scope: !126, file: !127, line: 35, baseType: !135, size: 16, offset: 176)
!137 = !DIDerivedType(tag: DW_TAG_member, name: "__list", scope: !126, file: !127, line: 36, baseType: !138, size: 128, offset: 192)
!138 = !DIDerivedType(tag: DW_TAG_typedef, name: "__pthread_list_t", file: !67, line: 55, baseType: !139)
!139 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "__pthread_internal_list", file: !67, line: 51, size: 128, elements: !140)
!140 = !{!141, !143}
!141 = !DIDerivedType(tag: DW_TAG_member, name: "__prev", scope: !139, file: !67, line: 53, baseType: !142, size: 64)
!142 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !139, size: 64)
!143 = !DIDerivedType(tag: DW_TAG_member, name: "__next", scope: !139, file: !67, line: 54, baseType: !142, size: 64, offset: 64)
!144 = !DIDerivedType(tag: DW_TAG_member, name: "__size", scope: !123, file: !58, line: 70, baseType: !145, size: 320)
!145 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 320, elements: !146)
!146 = !{!147}
!147 = !DISubrange(count: 40)
!148 = !DIDerivedType(tag: DW_TAG_member, name: "__align", scope: !123, file: !58, line: 71, baseType: !149, size: 64)
!149 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!150 = !DIGlobalVariableExpression(var: !151, expr: !DIExpression())
!151 = distinct !DIGlobalVariable(scope: null, file: !152, line: 12, type: !153, isLocal: true, isDefinition: true)
!152 = !DIFile(filename: "networking.c", directory: "/model", checksumkind: CSK_MD5, checksum: "79add59235b6623c09e54e83d575f957")
!153 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 88, elements: !154)
!154 = !{!155}
!155 = !DISubrange(count: 11)
!156 = !DIGlobalVariableExpression(var: !157, expr: !DIExpression())
!157 = distinct !DIGlobalVariable(name: "server", scope: !158, file: !2, line: 5, type: !170, isLocal: false, isDefinition: true)
!158 = distinct !DICompileUnit(language: DW_LANG_C11, file: !2, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, enums: !159, globals: !169, splitDebugInlining: false, nameTableKind: None)
!159 = !{!160, !165}
!160 = !DICompositeType(tag: DW_TAG_enumeration_type, file: !161, line: 168, baseType: !80, size: 32, elements: !162)
!161 = !DIFile(filename: "/usr/include/pthread.h", directory: "", checksumkind: CSK_MD5, checksum: "cbcd748b3d3ecaa7356dc2925b45d819")
!162 = !{!163, !164}
!163 = !DIEnumerator(name: "PTHREAD_CANCEL_ENABLE", value: 0)
!164 = !DIEnumerator(name: "PTHREAD_CANCEL_DISABLE", value: 1)
!165 = !DICompositeType(tag: DW_TAG_enumeration_type, file: !161, line: 175, baseType: !80, size: 32, elements: !166)
!166 = !{!167, !168}
!167 = !DIEnumerator(name: "PTHREAD_CANCEL_DEFERRED", value: 0)
!168 = !DIEnumerator(name: "PTHREAD_CANCEL_ASYNCHRONOUS", value: 1)
!169 = !{!0, !156}
!170 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "redisServer", file: !171, line: 1, size: 256, elements: !172)
!171 = !DIFile(filename: "./server.h", directory: "/model", checksumkind: CSK_MD5, checksum: "ed84590cc2e59afb3b32d91eb8088bce")
!172 = !{!173, !174, !175, !177}
!173 = !DIDerivedType(tag: DW_TAG_member, name: "pad", scope: !170, file: !171, line: 1, baseType: !149, size: 64)
!174 = !DIDerivedType(tag: DW_TAG_member, name: "verbosity", scope: !170, file: !171, line: 1, baseType: !34, size: 32, offset: 64)
!175 = !DIDerivedType(tag: DW_TAG_member, name: "bio_cpulist", scope: !170, file: !171, line: 1, baseType: !176, size: 64, offset: 128)
!176 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !4, size: 64)
!177 = !DIDerivedType(tag: DW_TAG_member, name: "dirty", scope: !170, file: !171, line: 1, baseType: !149, size: 64, offset: 192)
!178 = !DIGlobalVariableExpression(var: !179, expr: !DIExpression())
!179 = distinct !DIGlobalVariable(name: "io_threads_pending", scope: !180, file: !152, line: 7, type: !208, isLocal: false, isDefinition: true)
!180 = distinct !DICompileUnit(language: DW_LANG_C11, file: !152, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !181, globals: !182, splitDebugInlining: false, nameTableKind: None)
!181 = !{!149, !22}
!182 = !{!150, !178, !183}
!183 = !DIGlobalVariableExpression(var: !184, expr: !DIExpression())
!184 = distinct !DIGlobalVariable(name: "io_threads_mutex", scope: !180, file: !152, line: 8, type: !185, isLocal: false, isDefinition: true)
!185 = !DICompositeType(tag: DW_TAG_array_type, baseType: !186, size: 640, elements: !85)
!186 = !DIDerivedType(tag: DW_TAG_typedef, name: "pthread_mutex_t", file: !58, line: 72, baseType: !187)
!187 = distinct !DICompositeType(tag: DW_TAG_union_type, file: !58, line: 67, size: 320, elements: !188)
!188 = !{!189, !206, !207}
!189 = !DIDerivedType(tag: DW_TAG_member, name: "__data", scope: !187, file: !58, line: 69, baseType: !190, size: 320)
!190 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "__pthread_mutex_s", file: !127, line: 22, size: 320, elements: !191)
!191 = !{!192, !193, !194, !195, !196, !197, !198, !199}
!192 = !DIDerivedType(tag: DW_TAG_member, name: "__lock", scope: !190, file: !127, line: 24, baseType: !34, size: 32)
!193 = !DIDerivedType(tag: DW_TAG_member, name: "__count", scope: !190, file: !127, line: 25, baseType: !80, size: 32, offset: 32)
!194 = !DIDerivedType(tag: DW_TAG_member, name: "__owner", scope: !190, file: !127, line: 26, baseType: !34, size: 32, offset: 64)
!195 = !DIDerivedType(tag: DW_TAG_member, name: "__nusers", scope: !190, file: !127, line: 28, baseType: !80, size: 32, offset: 96)
!196 = !DIDerivedType(tag: DW_TAG_member, name: "__kind", scope: !190, file: !127, line: 32, baseType: !34, size: 32, offset: 128)
!197 = !DIDerivedType(tag: DW_TAG_member, name: "__spins", scope: !190, file: !127, line: 34, baseType: !135, size: 16, offset: 160)
!198 = !DIDerivedType(tag: DW_TAG_member, name: "__elision", scope: !190, file: !127, line: 35, baseType: !135, size: 16, offset: 176)
!199 = !DIDerivedType(tag: DW_TAG_member, name: "__list", scope: !190, file: !127, line: 36, baseType: !200, size: 128, offset: 192)
!200 = !DIDerivedType(tag: DW_TAG_typedef, name: "__pthread_list_t", file: !67, line: 55, baseType: !201)
!201 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "__pthread_internal_list", file: !67, line: 51, size: 128, elements: !202)
!202 = !{!203, !205}
!203 = !DIDerivedType(tag: DW_TAG_member, name: "__prev", scope: !201, file: !67, line: 53, baseType: !204, size: 64)
!204 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !201, size: 64)
!205 = !DIDerivedType(tag: DW_TAG_member, name: "__next", scope: !201, file: !67, line: 54, baseType: !204, size: 64, offset: 64)
!206 = !DIDerivedType(tag: DW_TAG_member, name: "__size", scope: !187, file: !58, line: 70, baseType: !145, size: 320)
!207 = !DIDerivedType(tag: DW_TAG_member, name: "__align", scope: !187, file: !58, line: 71, baseType: !149, size: 64)
!208 = !DICompositeType(tag: DW_TAG_array_type, baseType: !209, size: 128, elements: !85)
!209 = !DIDerivedType(tag: DW_TAG_atomic_type, baseType: !42)
!210 = distinct !DICompileUnit(language: DW_LANG_C11, file: !211, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, splitDebugInlining: false, nameTableKind: None)
!211 = !DIFile(filename: "zmalloc.c", directory: "/model", checksumkind: CSK_MD5, checksum: "67134cb287a6cdb23b72a572fd5c38e7")
!212 = distinct !DICompileUnit(language: DW_LANG_C11, file: !213, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, splitDebugInlining: false, nameTableKind: None)
!213 = !DIFile(filename: "adlist.c", directory: "/model", checksumkind: CSK_MD5, checksum: "e001e0d52f84eaeae45a50a06863cb0b")
!214 = distinct !DICompileUnit(language: DW_LANG_C11, file: !215, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !216, splitDebugInlining: false, nameTableKind: None)
!215 = !DIFile(filename: "setcpuaffinity.c", directory: "/model", checksumkind: CSK_MD5, checksum: "14261a6cb83c5857cd077224e81f6efb")
!216 = !{!217, !219}
!217 = !DIDerivedType(tag: DW_TAG_typedef, name: "__cpu_mask", file: !218, line: 32, baseType: !42)
!218 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/cpu-set.h", directory: "", checksumkind: CSK_MD5, checksum: "9c16aef82586f06f75bef014ade5a54b")
!219 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !217, size: 64)
!220 = !{!"clang"}
!221 = !{i32 7, !"Dwarf Version", i32 5}
!222 = !{i32 2, !"Debug Info Version", i32 3}
!223 = !{i32 1, !"wchar_size", i32 4}
!224 = !{i32 8, !"PIC Level", i32 2}
!225 = !{i32 7, !"PIE Level", i32 2}
!226 = !{i32 7, !"uwtable", i32 2}
!227 = !{i32 7, !"debug-info-assignment-tracking", i1 true}
!228 = distinct !DISubprogram(name: "zmalloc", scope: !211, file: !211, line: 2, type: !229, scopeLine: 2, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !210)
!229 = !DISubroutineType(types: !230)
!230 = !{!22, !231}
!231 = !DIDerivedType(tag: DW_TAG_typedef, name: "size_t", file: !232, line: 18, baseType: !42)
!232 = !DIFile(filename: "/usr/lib/clang/include/__stddef_size_t.h", directory: "", checksumkind: CSK_MD5, checksum: "2c44e821a2b1951cde2eb0fb2e656867")
!237 = !DILocation(line: 3, column: 13, scope: !228)
!238 = !DILocation(line: 4, column: 8, scope: !239)
!239 = distinct !DILexicalBlock(scope: !228, file: !211, line: 4, column: 7)
!240 = !DILocation(line: 4, column: 7, scope: !228)
!241 = !DILocation(line: 5, column: 5, scope: !239)
!242 = !DILocation(line: 6, column: 3, scope: !228)
!243 = !DISubprogram(name: "malloc", scope: !244, file: !244, line: 672, type: !229, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!244 = !DIFile(filename: "/usr/include/stdlib.h", directory: "", checksumkind: CSK_MD5, checksum: "7fa2ecb2348a66f8b44ab9a15abd0b72")
!245 = !DISubprogram(name: "abort", scope: !244, file: !244, line: 730, type: !246, flags: DIFlagPrototyped | DIFlagNoReturn, spFlags: DISPFlagOptimized)
!246 = !DISubroutineType(types: !247)
!247 = !{null}
!248 = distinct !DISubprogram(name: "zfree", scope: !211, file: !211, line: 8, type: !249, scopeLine: 8, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !210)
!249 = !DISubroutineType(types: !250)
!250 = !{null, !22}
!254 = !DILocation(line: 8, column: 23, scope: !248)
!255 = !DILocation(line: 8, column: 32, scope: !248)
!256 = !DISubprogram(name: "free", scope: !244, file: !244, line: 687, type: !249, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!257 = distinct !DISubprogram(name: "listCreate", scope: !213, file: !213, line: 5, type: !258, scopeLine: 5, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !212)
!258 = !DISubroutineType(types: !259)
!259 = !{!260}
!260 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !261, size: 64)
!261 = !DIDerivedType(tag: DW_TAG_typedef, name: "list", file: !102, line: 2, baseType: !262)
!262 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "list", file: !102, line: 2, size: 192, elements: !263)
!263 = !{!264, !273, !274}
!264 = !DIDerivedType(tag: DW_TAG_member, name: "head", scope: !262, file: !102, line: 2, baseType: !265, size: 64)
!265 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !266, size: 64)
!266 = !DIDerivedType(tag: DW_TAG_typedef, name: "listNode", file: !102, line: 1, baseType: !267)
!267 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "listNode", file: !102, line: 1, size: 192, elements: !268)
!268 = !{!269, !271, !272}
!269 = !DIDerivedType(tag: DW_TAG_member, name: "prev", scope: !267, file: !102, line: 1, baseType: !270, size: 64)
!270 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !267, size: 64)
!271 = !DIDerivedType(tag: DW_TAG_member, name: "next", scope: !267, file: !102, line: 1, baseType: !270, size: 64, offset: 64)
!272 = !DIDerivedType(tag: DW_TAG_member, name: "value", scope: !267, file: !102, line: 1, baseType: !22, size: 64, offset: 128)
!273 = !DIDerivedType(tag: DW_TAG_member, name: "tail", scope: !262, file: !102, line: 2, baseType: !265, size: 64, offset: 64)
!274 = !DIDerivedType(tag: DW_TAG_member, name: "len", scope: !262, file: !102, line: 2, baseType: !42, size: 64, offset: 128)
!277 = !DILocation(line: 6, column: 13, scope: !257)
!279 = !DILocation(line: 7, column: 11, scope: !257)
!280 = !DILocation(line: 9, column: 3, scope: !257)
!281 = distinct !DISubprogram(name: "listAddNodeTail", scope: !213, file: !213, line: 11, type: !282, scopeLine: 11, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !212)
!282 = !DISubroutineType(types: !283)
!283 = !{!260, !260, !22}
!289 = !DILocation(line: 12, column: 17, scope: !281)
!290 = !DILocation(line: 13, column: 6, scope: !281)
!291 = !DILocation(line: 13, column: 12, scope: !281)
!297 = !DILocation(line: 14, column: 6, scope: !281)
!298 = !DILocation(line: 14, column: 11, scope: !281)
!300 = !DILocation(line: 15, column: 16, scope: !281)
!304 = !DILocation(line: 15, column: 11, scope: !281)
!306 = !DILocation(line: 16, column: 7, scope: !307)
!307 = distinct !DILexicalBlock(scope: !281, file: !213, line: 16, column: 7)
!308 = !DILocation(line: 16, column: 7, scope: !281)
!309 = !DILocation(line: 0, scope: !307)
!311 = !DILocation(line: 20, column: 11, scope: !281)
!312 = !DILocation(line: 21, column: 6, scope: !281)
!313 = !DILocation(line: 21, column: 9, scope: !281)
!315 = !DILocation(line: 22, column: 3, scope: !281)
!316 = distinct !DISubprogram(name: "listDelNode", scope: !213, file: !213, line: 24, type: !317, scopeLine: 24, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !212)
!317 = !DISubroutineType(types: !318)
!318 = !{null, !260, !265}
!323 = !DILocation(line: 25, column: 13, scope: !324)
!324 = distinct !DILexicalBlock(scope: !316, file: !213, line: 25, column: 7)
!325 = !DILocation(line: 25, column: 7, scope: !324)
!326 = !DILocation(line: 0, scope: !324)
!327 = !DILocation(line: 25, column: 7, scope: !316)
!328 = !DILocation(line: 29, column: 7, scope: !329)
!329 = distinct !DILexicalBlock(scope: !316, file: !213, line: 29, column: 7)
!330 = !DILocation(line: 29, column: 7, scope: !316)
!331 = !DILocation(line: 0, scope: !329)
!332 = !DILocation(line: 33, column: 3, scope: !316)
!333 = !DILocation(line: 34, column: 6, scope: !316)
!334 = !DILocation(line: 34, column: 9, scope: !316)
!335 = !DILocation(line: 35, column: 1, scope: !316)
!336 = distinct !DISubprogram(name: "_serverLog", scope: !2, file: !2, line: 9, type: !337, scopeLine: 9, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !158)
!337 = !DISubroutineType(types: !338)
!338 = !{null, !34, !24}
!343 = !DILocation(line: 9, column: 55, scope: !336)
!344 = !DILocation(line: 9, column: 47, scope: !336)
!345 = !DILocation(line: 9, column: 87, scope: !336)
!346 = !DISubprogram(name: "fprintf", scope: !347, file: !347, line: 357, type: !348, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!347 = !DIFile(filename: "/usr/include/stdio.h", directory: "", checksumkind: CSK_MD5, checksum: "1e435c46987a169d9f9186f63a512303")
!348 = !DISubroutineType(types: !349)
!349 = !{!34, !350, !406, null}
!350 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !351)
!351 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !352, size: 64)
!352 = !DIDerivedType(tag: DW_TAG_typedef, name: "FILE", file: !353, line: 7, baseType: !354)
!353 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/types/FILE.h", directory: "", checksumkind: CSK_MD5, checksum: "571f9fb6223c42439075fdde11a0de5d")
!354 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "_IO_FILE", file: !355, line: 49, size: 1728, elements: !356)
!355 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/types/struct_FILE.h", directory: "", checksumkind: CSK_MD5, checksum: "7a6d4a00a37ee6b9a40cd04bd01f5d00")
!356 = !{!357, !358, !359, !360, !361, !362, !363, !364, !365, !366, !367, !368, !369, !372, !374, !375, !376, !379, !381, !383, !387, !390, !392, !395, !398, !399, !400, !401, !402}
!357 = !DIDerivedType(tag: DW_TAG_member, name: "_flags", scope: !354, file: !355, line: 51, baseType: !34, size: 32)
!358 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_read_ptr", scope: !354, file: !355, line: 54, baseType: !176, size: 64, offset: 64)
!359 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_read_end", scope: !354, file: !355, line: 55, baseType: !176, size: 64, offset: 128)
!360 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_read_base", scope: !354, file: !355, line: 56, baseType: !176, size: 64, offset: 192)
!361 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_write_base", scope: !354, file: !355, line: 57, baseType: !176, size: 64, offset: 256)
!362 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_write_ptr", scope: !354, file: !355, line: 58, baseType: !176, size: 64, offset: 320)
!363 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_write_end", scope: !354, file: !355, line: 59, baseType: !176, size: 64, offset: 384)
!364 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_buf_base", scope: !354, file: !355, line: 60, baseType: !176, size: 64, offset: 448)
!365 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_buf_end", scope: !354, file: !355, line: 61, baseType: !176, size: 64, offset: 512)
!366 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_save_base", scope: !354, file: !355, line: 64, baseType: !176, size: 64, offset: 576)
!367 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_backup_base", scope: !354, file: !355, line: 65, baseType: !176, size: 64, offset: 640)
!368 = !DIDerivedType(tag: DW_TAG_member, name: "_IO_save_end", scope: !354, file: !355, line: 66, baseType: !176, size: 64, offset: 704)
!369 = !DIDerivedType(tag: DW_TAG_member, name: "_markers", scope: !354, file: !355, line: 68, baseType: !370, size: 64, offset: 768)
!370 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !371, size: 64)
!371 = !DICompositeType(tag: DW_TAG_structure_type, name: "_IO_marker", file: !355, line: 36, flags: DIFlagFwdDecl)
!372 = !DIDerivedType(tag: DW_TAG_member, name: "_chain", scope: !354, file: !355, line: 70, baseType: !373, size: 64, offset: 832)
!373 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !354, size: 64)
!374 = !DIDerivedType(tag: DW_TAG_member, name: "_fileno", scope: !354, file: !355, line: 72, baseType: !34, size: 32, offset: 896)
!375 = !DIDerivedType(tag: DW_TAG_member, name: "_flags2", scope: !354, file: !355, line: 73, baseType: !34, size: 32, offset: 928)
!376 = !DIDerivedType(tag: DW_TAG_member, name: "_old_offset", scope: !354, file: !355, line: 74, baseType: !377, size: 64, offset: 960)
!377 = !DIDerivedType(tag: DW_TAG_typedef, name: "__off_t", file: !378, line: 152, baseType: !149)
!378 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/types.h", directory: "", checksumkind: CSK_MD5, checksum: "e1865d9fe29fe1b5ced550b7ba458f9e")
!379 = !DIDerivedType(tag: DW_TAG_member, name: "_cur_column", scope: !354, file: !355, line: 77, baseType: !380, size: 16, offset: 1024)
!380 = !DIBasicType(name: "unsigned short", size: 16, encoding: DW_ATE_unsigned)
!381 = !DIDerivedType(tag: DW_TAG_member, name: "_vtable_offset", scope: !354, file: !355, line: 78, baseType: !382, size: 8, offset: 1040)
!382 = !DIBasicType(name: "signed char", size: 8, encoding: DW_ATE_signed_char)
!383 = !DIDerivedType(tag: DW_TAG_member, name: "_shortbuf", scope: !354, file: !355, line: 79, baseType: !384, size: 8, offset: 1048)
!384 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 8, elements: !385)
!385 = !{!386}
!386 = !DISubrange(count: 1)
!387 = !DIDerivedType(tag: DW_TAG_member, name: "_lock", scope: !354, file: !355, line: 81, baseType: !388, size: 64, offset: 1088)
!388 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !389, size: 64)
!389 = !DIDerivedType(tag: DW_TAG_typedef, name: "_IO_lock_t", file: !355, line: 43, baseType: null)
!390 = !DIDerivedType(tag: DW_TAG_member, name: "_offset", scope: !354, file: !355, line: 89, baseType: !391, size: 64, offset: 1152)
!391 = !DIDerivedType(tag: DW_TAG_typedef, name: "__off64_t", file: !378, line: 153, baseType: !149)
!392 = !DIDerivedType(tag: DW_TAG_member, name: "_codecvt", scope: !354, file: !355, line: 91, baseType: !393, size: 64, offset: 1216)
!393 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !394, size: 64)
!394 = !DICompositeType(tag: DW_TAG_structure_type, name: "_IO_codecvt", file: !355, line: 37, flags: DIFlagFwdDecl)
!395 = !DIDerivedType(tag: DW_TAG_member, name: "_wide_data", scope: !354, file: !355, line: 92, baseType: !396, size: 64, offset: 1280)
!396 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !397, size: 64)
!397 = !DICompositeType(tag: DW_TAG_structure_type, name: "_IO_wide_data", file: !355, line: 38, flags: DIFlagFwdDecl)
!398 = !DIDerivedType(tag: DW_TAG_member, name: "_freeres_list", scope: !354, file: !355, line: 93, baseType: !373, size: 64, offset: 1344)
!399 = !DIDerivedType(tag: DW_TAG_member, name: "_freeres_buf", scope: !354, file: !355, line: 94, baseType: !22, size: 64, offset: 1408)
!400 = !DIDerivedType(tag: DW_TAG_member, name: "__pad5", scope: !354, file: !355, line: 95, baseType: !231, size: 64, offset: 1472)
!401 = !DIDerivedType(tag: DW_TAG_member, name: "_mode", scope: !354, file: !355, line: 96, baseType: !34, size: 32, offset: 1536)
!402 = !DIDerivedType(tag: DW_TAG_member, name: "_unused2", scope: !354, file: !355, line: 98, baseType: !403, size: 160, offset: 1568)
!403 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 160, elements: !404)
!404 = !{!405}
!405 = !DISubrange(count: 20)
!406 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !24)
!407 = distinct !DISubprogram(name: "redisSetCpuAffinity", scope: !2, file: !2, line: 10, type: !408, scopeLine: 10, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !158)
!408 = !DISubroutineType(types: !409)
!409 = !{null, !24}
!413 = !DILocation(line: 11, column: 8, scope: !414)
!414 = distinct !DILexicalBlock(scope: !407, file: !2, line: 11, column: 7)
!415 = !DILocation(line: 11, column: 7, scope: !407)
!416 = !DILocation(line: 13, column: 3, scope: !407)
!417 = !DILocation(line: 14, column: 1, scope: !407)
!418 = distinct !DISubprogram(name: "makeThreadKillable", scope: !2, file: !2, line: 15, type: !246, scopeLine: 15, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !158)
!419 = !DILocation(line: 16, column: 3, scope: !418)
!420 = !DILocation(line: 17, column: 3, scope: !418)
!421 = !DILocation(line: 18, column: 1, scope: !418)
!422 = !DISubprogram(name: "pthread_setcancelstate", scope: !161, file: !161, line: 521, type: !423, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!423 = !DISubroutineType(types: !424)
!424 = !{!34, !34, !425}
!425 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !34, size: 64)
!426 = !DISubprogram(name: "pthread_setcanceltype", scope: !161, file: !161, line: 525, type: !423, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!427 = distinct !DISubprogram(name: "main", scope: !2, file: !2, line: 19, type: !428, scopeLine: 19, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !158)
!428 = !DISubroutineType(types: !429)
!429 = !{!34}
!430 = !DILocation(line: 20, column: 20, scope: !427)
!434 = !DILocation(line: 21, column: 3, scope: !427)
!435 = !DILocation(line: 22, column: 3, scope: !427)
!436 = !DILocation(line: 23, column: 3, scope: !427)
!437 = distinct !DISubprogram(name: "setcpuaffinity", scope: !215, file: !215, line: 4, type: !408, scopeLine: 4, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !214)
!441 = !DIDerivedType(tag: DW_TAG_typedef, name: "cpu_set_t", file: !218, line: 42, baseType: !442)
!442 = distinct !DICompositeType(tag: DW_TAG_structure_type, file: !218, line: 39, size: 1024, elements: !443)
!443 = !{!444}
!444 = !DIDerivedType(tag: DW_TAG_member, name: "__bits", scope: !442, file: !218, line: 41, baseType: !445, size: 1024)
!445 = !DICompositeType(tag: DW_TAG_array_type, baseType: !217, size: 1024, elements: !446)
!446 = !{!447}
!447 = !DISubrange(count: 16)
!449 = distinct !DILexicalBlock(scope: !437, file: !215, line: 7, column: 3)
!451 = distinct !DILexicalBlock(scope: !452, file: !215, line: 9, column: 7)
!452 = distinct !DILexicalBlock(scope: !453, file: !215, line: 8, column: 9)
!453 = distinct !DILexicalBlock(scope: !449, file: !215, line: 7, column: 3)
!456 = !DILocation(line: 5, column: 3, scope: !437)
!457 = !DILocation(line: 6, column: 3, scope: !437)
!461 = !DILocation(line: 7, column: 33, scope: !453)
!463 = !DILocation(line: 7, column: 3, scope: !449)
!464 = !DILocation(line: 9, column: 7, scope: !451)
!466 = !DILocation(line: 10, column: 26, scope: !437)
!467 = !DILocation(line: 10, column: 3, scope: !437)
!468 = !DILocation(line: 11, column: 1, scope: !437)
!469 = !DILocation(line: 8, column: 19, scope: !452)
!470 = !DILocation(line: 7, column: 38, scope: !453)
!471 = distinct !{!471, !463, !472, !473}
!472 = !DILocation(line: 9, column: 7, scope: !449)
!473 = !{!"llvm.loop.mustprogress"}
!474 = !DISubprogram(name: "pthread_self", scope: !161, file: !161, line: 273, type: !475, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!475 = !DISubroutineType(types: !476)
!476 = !{!57}
!477 = !DISubprogram(name: "pthread_setaffinity_np", scope: !161, file: !161, line: 489, type: !478, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!478 = !DISubroutineType(types: !479)
!479 = !{!34, !57, !231, !480}
!480 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !481, size: 64)
!481 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !441)
!482 = distinct !DISubprogram(name: "loadConfig", scope: !9, file: !9, line: 8, type: !408, scopeLine: 8, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !20)
!486 = distinct !DILexicalBlock(scope: !482, file: !9, line: 9, column: 3)
!490 = !DILocation(line: 9, column: 47, scope: !491)
!491 = distinct !DILexicalBlock(scope: !486, file: !9, line: 9, column: 3)
!494 = !DILocation(line: 9, column: 3, scope: !486)
!495 = !DILocation(line: 12, column: 1, scope: !482)
!496 = !DILocation(line: 10, column: 12, scope: !497)
!497 = distinct !DILexicalBlock(scope: !491, file: !9, line: 10, column: 9)
!499 = !DILocation(line: 10, column: 18, scope: !497)
!500 = !DILocation(line: 10, column: 9, scope: !491)
!501 = !DILocation(line: 11, column: 26, scope: !497)
!503 = !DILocation(line: 11, column: 31, scope: !497)
!504 = !DILocation(line: 11, column: 7, scope: !497)
!505 = !DILocation(line: 9, column: 54, scope: !491)
!506 = distinct !{!506, !494, !507, !473}
!507 = !DILocation(line: 11, column: 33, scope: !486)
!508 = distinct !DISubprogram(name: "bioInit", scope: !40, file: !40, line: 14, type: !246, scopeLine: 14, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
!511 = distinct !DILexicalBlock(scope: !508, file: !40, line: 15, column: 3)
!513 = distinct !DILexicalBlock(scope: !508, file: !40, line: 22, column: 3)
!515 = distinct !DILexicalBlock(scope: !516, file: !40, line: 22, column: 42)
!516 = distinct !DILexicalBlock(scope: !513, file: !40, line: 22, column: 3)
!520 = !DILocation(line: 16, column: 5, scope: !521)
!521 = distinct !DILexicalBlock(scope: !522, file: !40, line: 15, column: 41)
!522 = distinct !DILexicalBlock(scope: !511, file: !40, line: 15, column: 3)
!523 = !DILocation(line: 17, column: 5, scope: !521)
!524 = !DILocation(line: 18, column: 19, scope: !521)
!525 = !DILocation(line: 18, column: 17, scope: !521)
!526 = !DILocation(line: 19, column: 19, scope: !521)
!527 = !DILocation(line: 19, column: 17, scope: !521)
!528 = !DILocation(line: 20, column: 20, scope: !521)
!532 = !DILocation(line: 23, column: 5, scope: !515)
!533 = !DILocation(line: 24, column: 9, scope: !534)
!534 = distinct !DILexicalBlock(scope: !515, file: !40, line: 24, column: 9)
!535 = !DILocation(line: 24, column: 71, scope: !534)
!536 = !DILocation(line: 24, column: 9, scope: !515)
!537 = !DILocation(line: 25, column: 7, scope: !534)
!538 = !DILocation(line: 27, column: 3, scope: !516)
!539 = !DILocation(line: 28, column: 1, scope: !508)
!540 = !DISubprogram(name: "pthread_mutex_init", scope: !161, file: !161, line: 781, type: !541, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!541 = !DISubroutineType(types: !542)
!542 = !{!34, !543, !544}
!543 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !122, size: 64)
!544 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !545, size: 64)
!545 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !546)
!546 = !DIDerivedType(tag: DW_TAG_typedef, name: "pthread_mutexattr_t", file: !58, line: 36, baseType: !547)
!547 = distinct !DICompositeType(tag: DW_TAG_union_type, file: !58, line: 32, size: 32, elements: !548)
!548 = !{!549, !553}
!549 = !DIDerivedType(tag: DW_TAG_member, name: "__size", scope: !547, file: !58, line: 34, baseType: !550, size: 32)
!550 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 32, elements: !551)
!551 = !{!552}
!552 = !DISubrange(count: 4)
!553 = !DIDerivedType(tag: DW_TAG_member, name: "__align", scope: !547, file: !58, line: 35, baseType: !34, size: 32)
!554 = !DISubprogram(name: "pthread_cond_init", scope: !161, file: !161, line: 1112, type: !555, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!555 = !DISubroutineType(types: !556)
!556 = !{!34, !557, !559}
!557 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !558)
!558 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !62, size: 64)
!559 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !560)
!560 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !561, size: 64)
!561 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !562)
!562 = !DIDerivedType(tag: DW_TAG_typedef, name: "pthread_condattr_t", file: !58, line: 45, baseType: !563)
!563 = distinct !DICompositeType(tag: DW_TAG_union_type, file: !58, line: 41, size: 32, elements: !564)
!564 = !{!565, !566}
!565 = !DIDerivedType(tag: DW_TAG_member, name: "__size", scope: !563, file: !58, line: 43, baseType: !550, size: 32)
!566 = !DIDerivedType(tag: DW_TAG_member, name: "__align", scope: !563, file: !58, line: 44, baseType: !34, size: 32)
!567 = distinct !DISubprogram(name: "bioProcessBackgroundJobs", scope: !40, file: !40, line: 36, type: !568, scopeLine: 36, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
!568 = !DISubroutineType(types: !569)
!569 = !{!22, !22}
!574 = !DIDerivedType(tag: DW_TAG_typedef, name: "sigset_t", file: !575, line: 7, baseType: !576)
!575 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/types/sigset_t.h", directory: "", checksumkind: CSK_MD5, checksum: "c2b978aaf49d5c0e2b1e9c2e1b7f7848")
!576 = !DIDerivedType(tag: DW_TAG_typedef, name: "__sigset_t", file: !577, line: 8, baseType: !578)
!577 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/types/__sigset_t.h", directory: "", checksumkind: CSK_MD5, checksum: "acc6b14c0967857fec362a8d433e1cf2")
!578 = distinct !DICompositeType(tag: DW_TAG_structure_type, file: !577, line: 5, size: 1024, elements: !579)
!579 = !{!580}
!580 = !DIDerivedType(tag: DW_TAG_member, name: "__val", scope: !578, file: !577, line: 7, baseType: !581, size: 1024)
!581 = !DICompositeType(tag: DW_TAG_array_type, baseType: !42, size: 1024, elements: !446)
!583 = distinct !DILexicalBlock(scope: !567, file: !40, line: 50, column: 13)
!587 = !DILocation(line: 37, column: 24, scope: !567)
!588 = !DILocation(line: 38, column: 3, scope: !567)
!589 = !DILocation(line: 39, column: 12, scope: !590)
!590 = distinct !DILexicalBlock(scope: !567, file: !40, line: 39, column: 7)
!591 = !DILocation(line: 39, column: 7, scope: !567)
!592 = !DILocation(line: 40, column: 5, scope: !593)
!593 = distinct !DILexicalBlock(scope: !594, file: !40, line: 40, column: 5)
!594 = distinct !DILexicalBlock(scope: !595, file: !40, line: 40, column: 5)
!595 = distinct !DILexicalBlock(scope: !590, file: !40, line: 39, column: 28)
!596 = !DILocation(line: 40, column: 5, scope: !594)
!597 = !DILocation(line: 65, column: 1, scope: !567)
!598 = !DILocation(line: 41, column: 5, scope: !595)
!599 = !DILocation(line: 43, column: 30, scope: !567)
!601 = !DILocation(line: 43, column: 3, scope: !567)
!602 = !DILocation(line: 44, column: 3, scope: !567)
!603 = !DILocation(line: 45, column: 23, scope: !567)
!604 = !DILocation(line: 45, column: 3, scope: !567)
!605 = !DILocation(line: 46, column: 3, scope: !567)
!606 = !DILocation(line: 47, column: 3, scope: !567)
!607 = !DILocation(line: 48, column: 7, scope: !608)
!608 = distinct !DILexicalBlock(scope: !567, file: !40, line: 48, column: 7)
!609 = !DILocation(line: 48, column: 7, scope: !567)
!610 = !DILocation(line: 49, column: 5, scope: !611)
!611 = distinct !DILexicalBlock(scope: !612, file: !40, line: 49, column: 5)
!612 = distinct !DILexicalBlock(scope: !608, file: !40, line: 49, column: 5)
!613 = !DILocation(line: 49, column: 5, scope: !612)
!614 = !DILocation(line: 50, column: 3, scope: !567)
!615 = !DILocation(line: 52, column: 9, scope: !616)
!616 = distinct !DILexicalBlock(scope: !583, file: !40, line: 52, column: 9)
!617 = !DILocation(line: 52, column: 36, scope: !616)
!618 = !DILocation(line: 52, column: 9, scope: !583)
!619 = !DILocation(line: 53, column: 7, scope: !620)
!620 = distinct !DILexicalBlock(scope: !616, file: !40, line: 52, column: 42)
!621 = !DILocation(line: 54, column: 7, scope: !620)
!622 = !DILocation(line: 56, column: 10, scope: !583)
!625 = !DILocation(line: 57, column: 17, scope: !583)
!626 = !DILocation(line: 58, column: 5, scope: !583)
!627 = !DILocation(line: 59, column: 5, scope: !583)
!628 = !DILocation(line: 60, column: 21, scope: !583)
!629 = !DILocation(line: 60, column: 5, scope: !583)
!630 = !DILocation(line: 61, column: 17, scope: !583)
!631 = !DILocation(line: 61, column: 5, scope: !583)
!632 = !DILocation(line: 62, column: 22, scope: !583)
!633 = !DILocation(line: 63, column: 3, scope: !567)
!634 = distinct !{!634, !614, !633}
!635 = !DISubprogram(name: "pthread_create", scope: !161, file: !161, line: 202, type: !636, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!636 = !DISubroutineType(types: !637)
!637 = !{!34, !638, !640, !651, !652}
!638 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !639)
!639 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !57, size: 64)
!640 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !641)
!641 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !642, size: 64)
!642 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !643)
!643 = !DIDerivedType(tag: DW_TAG_typedef, name: "pthread_attr_t", file: !58, line: 62, baseType: !644)
!644 = distinct !DICompositeType(tag: DW_TAG_union_type, name: "pthread_attr_t", file: !58, line: 56, size: 448, elements: !645)
!645 = !{!646, !650}
!646 = !DIDerivedType(tag: DW_TAG_member, name: "__size", scope: !644, file: !58, line: 58, baseType: !647, size: 448)
!647 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 448, elements: !648)
!648 = !{!649}
!649 = !DISubrange(count: 56)
!650 = !DIDerivedType(tag: DW_TAG_member, name: "__align", scope: !644, file: !58, line: 59, baseType: !149, size: 64)
!651 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !568, size: 64)
!652 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !22)
!653 = !DISubprogram(name: "exit", scope: !244, file: !244, line: 756, type: !654, flags: DIFlagPrototyped | DIFlagNoReturn, spFlags: DISPFlagOptimized)
!654 = !DISubroutineType(types: !655)
!655 = !{null, !34}
!656 = !DISubprogram(name: "pthread_mutex_lock", scope: !161, file: !161, line: 794, type: !657, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!657 = !DISubroutineType(types: !658)
!658 = !{!34, !543}
!659 = !DISubprogram(name: "sigemptyset", scope: !660, file: !660, line: 199, type: !661, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!660 = !DIFile(filename: "/usr/include/signal.h", directory: "", checksumkind: CSK_MD5, checksum: "889444797eff632f3342b063de2e2650")
!661 = !DISubroutineType(types: !662)
!662 = !{!34, !663}
!663 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !574, size: 64)
!664 = !DISubprogram(name: "sigaddset", scope: !660, file: !660, line: 205, type: !665, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!665 = !DISubroutineType(types: !666)
!666 = !{!34, !663, !34}
!667 = !DISubprogram(name: "pthread_sigmask", scope: !668, file: !668, line: 31, type: !669, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!668 = !DIFile(filename: "/usr/include/x86_64-linux-gnu/bits/sigthread.h", directory: "", checksumkind: CSK_MD5, checksum: "869117e15200c1987749f8ed2fd84be3")
!669 = !DISubroutineType(types: !670)
!670 = !{!34, !34, !671, !674}
!671 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !672)
!672 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !673, size: 64)
!673 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !576)
!674 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !675)
!675 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !576, size: 64)
!676 = !DISubprogram(name: "pthread_cond_wait", scope: !161, file: !161, line: 1133, type: !677, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!677 = !DISubroutineType(types: !678)
!678 = !{!34, !557, !679}
!679 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !543)
!680 = !DISubprogram(name: "pthread_mutex_unlock", scope: !161, file: !161, line: 835, type: !657, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!681 = distinct !DISubprogram(name: "bioSubmitJob", scope: !40, file: !40, line: 29, type: !682, scopeLine: 29, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
!682 = !DISubroutineType(types: !683)
!683 = !{null, !34, !22}
!688 = !DILocation(line: 30, column: 23, scope: !681)
!689 = !DILocation(line: 30, column: 3, scope: !681)
!690 = !DILocation(line: 31, column: 19, scope: !681)
!691 = !DILocation(line: 31, column: 3, scope: !681)
!692 = !DILocation(line: 32, column: 3, scope: !681)
!693 = !DILocation(line: 32, column: 20, scope: !681)
!694 = !DILocation(line: 33, column: 24, scope: !681)
!695 = !DILocation(line: 33, column: 3, scope: !681)
!696 = !DILocation(line: 34, column: 3, scope: !681)
!697 = !DILocation(line: 35, column: 1, scope: !681)
!698 = !DISubprogram(name: "pthread_cond_signal", scope: !161, file: !161, line: 1121, type: !699, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!699 = !DISubroutineType(types: !700)
!700 = !{!34, !558}
!701 = distinct !DISubprogram(name: "bioCollectDone", scope: !40, file: !40, line: 66, type: !654, scopeLine: 66, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
!705 = distinct !DILexicalBlock(scope: !701, file: !40, line: 68, column: 38)
!707 = !DILocation(line: 67, column: 23, scope: !701)
!708 = !DILocation(line: 67, column: 3, scope: !701)
!709 = !DILocation(line: 68, column: 10, scope: !701)
!710 = !DILocation(line: 68, column: 3, scope: !701)
!711 = !DILocation(line: 69, column: 20, scope: !705)
!713 = !DILocation(line: 70, column: 10, scope: !705)
!714 = !DILocation(line: 70, column: 5, scope: !705)
!715 = !DILocation(line: 71, column: 5, scope: !705)
!716 = distinct !{!716, !710, !717, !473}
!717 = !DILocation(line: 72, column: 3, scope: !701)
!718 = !DILocation(line: 73, column: 3, scope: !701)
!719 = !DILocation(line: 74, column: 1, scope: !701)
!720 = distinct !DISubprogram(name: "IOThreadMain", scope: !152, file: !152, line: 9, type: !568, scopeLine: 9, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !180)
!727 = distinct !DILexicalBlock(scope: !728, file: !152, line: 16, column: 5)
!728 = distinct !DILexicalBlock(scope: !720, file: !152, line: 15, column: 13)
!731 = !DILocation(line: 10, column: 13, scope: !720)
!732 = !DILocation(line: 11, column: 3, scope: !720)
!733 = !DILocation(line: 12, column: 3, scope: !720)
!734 = !DILocation(line: 13, column: 22, scope: !720)
!735 = !DILocation(line: 13, column: 3, scope: !720)
!736 = !DILocation(line: 14, column: 30, scope: !720)
!737 = !DILocation(line: 14, column: 3, scope: !720)
!738 = !DILocation(line: 15, column: 3, scope: !720)
!740 = !DILocation(line: 17, column: 11, scope: !741)
!741 = distinct !DILexicalBlock(scope: !742, file: !152, line: 17, column: 11)
!742 = distinct !DILexicalBlock(scope: !727, file: !152, line: 16, column: 5)
!743 = !DILocation(line: 17, column: 48, scope: !741)
!744 = !DILocation(line: 16, column: 35, scope: !742)
!745 = !DILocation(line: 17, column: 11, scope: !742)
!746 = distinct !{!746, !738, !747}
!747 = !DILocation(line: 25, column: 3, scope: !720)
!748 = !DILocation(line: 19, column: 9, scope: !749)
!749 = distinct !DILexicalBlock(scope: !728, file: !152, line: 19, column: 9)
!750 = !DILocation(line: 19, column: 46, scope: !749)
!751 = !DILocation(line: 19, column: 9, scope: !728)
!752 = !DILocation(line: 20, column: 7, scope: !753)
!753 = distinct !DILexicalBlock(scope: !749, file: !152, line: 19, column: 52)
!754 = !DILocation(line: 21, column: 7, scope: !753)
!755 = !DILocation(line: 22, column: 7, scope: !753)
!756 = !DILocation(line: 24, column: 5, scope: !728)
!757 = !DISubprogram(name: "snprintf", scope: !347, file: !347, line: 385, type: !758, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!758 = !DISubroutineType(types: !759)
!759 = !{!34, !760, !231, !406, null}
!760 = !DIDerivedType(tag: DW_TAG_restrict_type, baseType: !176)
!761 = !DISubprogram(name: "pthread_setname_np", scope: !161, file: !161, line: 463, type: !762, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!762 = !DISubroutineType(types: !763)
!763 = !{!34, !57, !24}
!764 = distinct !DISubprogram(name: "initThreadedIO", scope: !152, file: !152, line: 28, type: !246, scopeLine: 28, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !180)
!767 = distinct !DILexicalBlock(scope: !764, file: !152, line: 29, column: 3)
!769 = distinct !DILexicalBlock(scope: !770, file: !152, line: 29, column: 41)
!770 = distinct !DILexicalBlock(scope: !767, file: !152, line: 29, column: 3)
!774 = !DILocation(line: 30, column: 5, scope: !769)
!775 = !DILocation(line: 31, column: 5, scope: !769)
!776 = !DILocation(line: 32, column: 5, scope: !769)
!777 = !DILocation(line: 33, column: 5, scope: !769)
!778 = !DILocation(line: 34, column: 3, scope: !770)
!779 = !DILocation(line: 35, column: 1, scope: !764)
;M1 !780 = distinct !DISubprogram(name: "noteStart", scope: !40, file: !40, line: 90, type: !568, scopeLine: 90, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
;M7 !781 = distinct !DISubprogram(name: "listRotate", scope: !40, file: !40, line: 90, type: !568, scopeLine: 90, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
;M8 !781 = distinct !DISubprogram(name: "listRotate", scope: !40, file: !40, line: 90, type: !568, scopeLine: 90, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
;M9 !782 = distinct !DISubprogram(name: "doneCreate", scope: !40, file: !40, line: 90, type: !568, scopeLine: 90, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
;M9 !783 = !DILocation(line: 91, scope: !782)
;M10 !782 = distinct !DISubprogram(name: "doneCreate", scope: !40, file: !40, line: 90, type: !568, scopeLine: 90, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !39)
;M10 !783 = !DILocation(line: 91, scope: !782)

;--- bio.ll
source_filename = "bio.c"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%union.pthread_mutex_t = type { %struct.__pthread_mutex_s }
%struct.__pthread_mutex_s = type { i32, i32, i32, i32, i32, i16, i16, %struct.__pthread_internal_list }
%struct.__pthread_internal_list = type { ptr, ptr }
%union.pthread_cond_t = type { %struct.__pthread_cond_s }
%struct.__pthread_cond_s = type { %union.__atomic_wide_counter, %union.__atomic_wide_counter, [2 x i32], [2 x i32], i32, i32, [2 x i32] }
%union.__atomic_wide_counter = type { i64 }
%struct.redisServer = type { i64, i32, ptr, i64 }
%struct.__sigset_t = type { [16 x i64] }

@bio_mutex = internal global [3 x %union.pthread_mutex_t] zeroinitializer, align 16
@bio_newjob_cond = internal global [3 x %union.pthread_cond_t] zeroinitializer, align 16
@bio_jobs = internal unnamed_addr global [3 x ptr] zeroinitializer, align 16
@bio_done = internal unnamed_addr global [3 x ptr] zeroinitializer, align 16
@bio_pending = internal unnamed_addr global [3 x i64] zeroinitializer, align 16
@server = external local_unnamed_addr global %struct.redisServer, align 8
@.str = private unnamed_addr constant [35 x i8] c"bio thread started with wrong type\00", align 1
@.str.1 = private unnamed_addr constant [19 x i8] c"can't mask SIGALRM\00", align 1
@llvm.used = appending global [1 x ptr] [ptr @tsan.module_ctor], section "llvm.metadata"
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor, ptr null }]

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @bioInit() local_unnamed_addr #0 {
entry:
  %t = alloca i64, align 8
  %call = tail call i32 @pthread_mutex_init(ptr noundef nonnull @bio_mutex, ptr noundef null) #8
  %call3 = tail call i32 @pthread_cond_init(ptr noundef nonnull @bio_newjob_cond, ptr noundef null) #8
  %call4 = tail call ptr @listCreate() #8
  store ptr %call4, ptr @bio_jobs, align 16, !tbaa !8
  %call7 = tail call ptr @listCreate() #8
  store ptr %call7, ptr @bio_done, align 16, !tbaa !8
  store i64 0, ptr @bio_pending, align 16, !tbaa !12
  %call.1 = tail call i32 @pthread_mutex_init(ptr noundef nonnull getelementptr inbounds ([3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 1), ptr noundef null) #8
  %call3.1 = tail call i32 @pthread_cond_init(ptr noundef nonnull getelementptr inbounds ([3 x %union.pthread_cond_t], ptr @bio_newjob_cond, i64 0, i64 1), ptr noundef null) #8
  %call4.1 = tail call ptr @listCreate() #8
  store ptr %call4.1, ptr getelementptr inbounds ([3 x ptr], ptr @bio_jobs, i64 0, i64 1), align 8, !tbaa !8
  %call7.1 = tail call ptr @listCreate() #8
  store ptr %call7.1, ptr getelementptr inbounds ([3 x ptr], ptr @bio_done, i64 0, i64 1), align 8, !tbaa !8
  store i64 0, ptr getelementptr inbounds ([3 x i64], ptr @bio_pending, i64 0, i64 1), align 8, !tbaa !12
  %call.2 = tail call i32 @pthread_mutex_init(ptr noundef nonnull getelementptr inbounds ([3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 2), ptr noundef null) #8
  %call3.2 = tail call i32 @pthread_cond_init(ptr noundef nonnull getelementptr inbounds ([3 x %union.pthread_cond_t], ptr @bio_newjob_cond, i64 0, i64 2), ptr noundef null) #8
  %call4.2 = tail call ptr @listCreate() #8
  store ptr %call4.2, ptr getelementptr inbounds ([3 x ptr], ptr @bio_jobs, i64 0, i64 2), align 16, !tbaa !8
  %call7.2 = tail call ptr @listCreate() #8
  store ptr %call7.2, ptr getelementptr inbounds ([3 x ptr], ptr @bio_done, i64 0, i64 2), align 16, !tbaa !8
  store i64 0, ptr getelementptr inbounds ([3 x i64], ptr @bio_pending, i64 0, i64 2), align 16, !tbaa !12
  call void @llvm.lifetime.start.p0(i64 8, ptr nonnull %t) #8
  %call17 = call i32 @pthread_create(ptr noundef nonnull %t, ptr noundef null, ptr noundef nonnull @bioProcessBackgroundJobs, ptr noundef null) #8
  %cmp18.not = icmp eq i32 %call17, 0
  br i1 %cmp18.not, label %if.end, label %if.then

if.then:                                          ; preds = %if.end.1, %if.end, %entry
  call void @exit(i32 noundef 1) #9
  unreachable

if.end:                                           ; preds = %entry
  call void @llvm.lifetime.end.p0(i64 8, ptr nonnull %t) #8
  call void @llvm.lifetime.start.p0(i64 8, ptr nonnull %t) #8
  %call17.1 = call i32 @pthread_create(ptr noundef nonnull %t, ptr noundef null, ptr noundef nonnull @bioProcessBackgroundJobs, ptr noundef nonnull inttoptr (i64 1 to ptr)) #8
  %cmp18.not.1 = icmp eq i32 %call17.1, 0
  br i1 %cmp18.not.1, label %if.end.1, label %if.then

if.end.1:                                         ; preds = %if.end
  call void @llvm.lifetime.end.p0(i64 8, ptr nonnull %t) #8
  call void @llvm.lifetime.start.p0(i64 8, ptr nonnull %t) #8
  %call17.2 = call i32 @pthread_create(ptr noundef nonnull %t, ptr noundef null, ptr noundef nonnull @bioProcessBackgroundJobs, ptr noundef nonnull inttoptr (i64 2 to ptr)) #8
  %cmp18.not.2 = icmp eq i32 %call17.2, 0
  br i1 %cmp18.not.2, label %if.end.2, label %if.then

if.end.2:                                         ; preds = %if.end.1
  call void @llvm.lifetime.end.p0(i64 8, ptr nonnull %t) #8
  ret void
}

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: nounwind
declare i32 @pthread_mutex_init(ptr noundef, ptr noundef) local_unnamed_addr #2

; Function Attrs: nounwind
declare i32 @pthread_cond_init(ptr noundef, ptr noundef) local_unnamed_addr #2

declare ptr @listCreate() local_unnamed_addr #3

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: nounwind
declare i32 @pthread_create(ptr noundef, ptr noundef, ptr noundef, ptr noundef) local_unnamed_addr #2

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local noalias noundef ptr @bioProcessBackgroundJobs(ptr noundef %arg) #0 {
entry:
  %sigset = alloca %struct.__sigset_t, align 8
  %0 = ptrtoint ptr %arg to i64
  call void @llvm.lifetime.start.p0(i64 128, ptr nonnull %sigset) #8
  %cmp = icmp ugt ptr %arg, inttoptr (i64 2 to ptr)
  br i1 %cmp, label %do.body, label %if.end3

do.body:                                          ; preds = %entry
  %1 = load i32, ptr getelementptr inbounds (%struct.redisServer, ptr @server, i64 0, i32 1), align 8, !tbaa !14
  %cmp1 = icmp slt i32 %1, 4
  br i1 %cmp1, label %if.then2, label %do.end

if.then2:                                         ; preds = %do.body
  tail call void @_serverLog(i32 noundef 3, ptr noundef nonnull @.str) #8
  br label %do.end

do.end:                                           ; preds = %if.then2, %do.body
  call void @llvm.lifetime.end.p0(i64 128, ptr nonnull %sigset) #8
  ret ptr null

if.end3:                                          ; preds = %entry
  %2 = load ptr, ptr getelementptr inbounds (%struct.redisServer, ptr @server, i64 0, i32 2), align 8, !tbaa !18
  tail call void @redisSetCpuAffinity(ptr noundef %2) #8
  tail call void @makeThreadKillable() #8
  %arrayidx = getelementptr inbounds [3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 %0
  %call = tail call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx) #8
  %call4 = call i32 @sigemptyset(ptr noundef nonnull %sigset) #8
  %call5 = call i32 @sigaddset(ptr noundef nonnull %sigset, i32 noundef 14) #8
  %call6 = call i32 @pthread_sigmask(i32 noundef 0, ptr noundef nonnull %sigset, ptr noundef null) #8
  %tobool.not = icmp eq i32 %call6, 0
  br i1 %tobool.not, label %if.end14, label %do.body8

do.body8:                                         ; preds = %if.end3
  %3 = load i32, ptr getelementptr inbounds (%struct.redisServer, ptr @server, i64 0, i32 1), align 8, !tbaa !14
  %cmp9 = icmp slt i32 %3, 4
  br i1 %cmp9, label %if.then10, label %if.end14

if.then10:                                        ; preds = %do.body8
  call void @_serverLog(i32 noundef 3, ptr noundef nonnull @.str.1) #8
  br label %if.end14

if.end14:                                         ; preds = %if.then10, %do.body8, %if.end3
  %arrayidx15 = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %0
  %arrayidx27 = getelementptr inbounds [3 x ptr], ptr @bio_done, i64 0, i64 %0
  %arrayidx30 = getelementptr inbounds [3 x i64], ptr @bio_pending, i64 0, i64 %0
  %arrayidx18 = getelementptr inbounds [3 x %union.pthread_cond_t], ptr @bio_newjob_cond, i64 0, i64 %0
  br label %while.cond

while.cond:                                       ; preds = %while.cond.backedge, %if.end14
  %4 = load ptr, ptr %arrayidx15, align 8, !tbaa !8
  %len = getelementptr inbounds i8, ptr %4, i64 16
  %5 = load i64, ptr %len, align 8, !tbaa !19
  %cmp16 = icmp eq i64 %5, 0
  br i1 %cmp16, label %if.then17, label %if.end21

if.then17:                                        ; preds = %while.cond
  %call20 = call i32 @pthread_cond_wait(ptr noundef nonnull %arrayidx18, ptr noundef nonnull %arrayidx) #8
  br label %while.cond.backedge

if.end21:                                         ; preds = %while.cond
  %6 = load ptr, ptr %4, align 8, !tbaa !21
  %value = getelementptr inbounds i8, ptr %6, i64 16
  %7 = load ptr, ptr %value, align 8, !tbaa !22
  %call24 = call i32 @pthread_mutex_unlock(ptr noundef nonnull %arrayidx) #8
  %call26 = call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx) #8
  %8 = load ptr, ptr %arrayidx27, align 8, !tbaa !8
  %call28 = call ptr @listAddNodeTail(ptr noundef %8, ptr noundef %7) #8
  %9 = load ptr, ptr %arrayidx15, align 8, !tbaa !8
  call void @listDelNode(ptr noundef %9, ptr noundef %6) #8
  %10 = load i64, ptr %arrayidx30, align 8, !tbaa !12
  %dec = add i64 %10, -1
  store i64 %dec, ptr %arrayidx30, align 8, !tbaa !12
  br label %while.cond.backedge

while.cond.backedge:                              ; preds = %if.end21, %if.then17
  br label %while.cond
}

; Function Attrs: noreturn nounwind
declare void @exit(i32 noundef) local_unnamed_addr #4

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @bioSubmitJob(i32 noundef %type, ptr noundef %job) local_unnamed_addr #0 {
entry:
  %idxprom = sext i32 %type to i64
  %arrayidx = getelementptr inbounds [3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 %idxprom
  %call = tail call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx) #8
  %arrayidx2 = getelementptr inbounds [3 x ptr], ptr @bio_jobs, i64 0, i64 %idxprom
  %0 = load ptr, ptr %arrayidx2, align 8, !tbaa !8
  %call3 = tail call ptr @listAddNodeTail(ptr noundef %0, ptr noundef %job) #8
  %arrayidx5 = getelementptr inbounds [3 x i64], ptr @bio_pending, i64 0, i64 %idxprom
  %1 = load i64, ptr %arrayidx5, align 8, !tbaa !12
  %inc = add i64 %1, 1
  store i64 %inc, ptr %arrayidx5, align 8, !tbaa !12
  %arrayidx7 = getelementptr inbounds [3 x %union.pthread_cond_t], ptr @bio_newjob_cond, i64 0, i64 %idxprom
  %call8 = tail call i32 @pthread_cond_signal(ptr noundef nonnull %arrayidx7) #8
  %call11 = tail call i32 @pthread_mutex_unlock(ptr noundef nonnull %arrayidx) #8
  ret void
}

; Function Attrs: nounwind
declare i32 @pthread_mutex_lock(ptr noundef) local_unnamed_addr #2

declare ptr @listAddNodeTail(ptr noundef, ptr noundef) local_unnamed_addr #3

; Function Attrs: nounwind
declare i32 @pthread_cond_signal(ptr noundef) local_unnamed_addr #2

; Function Attrs: nounwind
declare i32 @pthread_mutex_unlock(ptr noundef) local_unnamed_addr #2

declare void @_serverLog(i32 noundef, ptr noundef) local_unnamed_addr #3

declare void @redisSetCpuAffinity(ptr noundef) local_unnamed_addr #3

declare void @makeThreadKillable() local_unnamed_addr #3

; Function Attrs: nounwind
declare i32 @sigemptyset(ptr noundef) local_unnamed_addr #2

; Function Attrs: nounwind
declare i32 @sigaddset(ptr noundef, i32 noundef) local_unnamed_addr #2

; Function Attrs: nounwind
declare i32 @pthread_sigmask(i32 noundef, ptr noundef, ptr noundef) local_unnamed_addr #2

declare i32 @pthread_cond_wait(ptr noundef, ptr noundef) local_unnamed_addr #3

declare void @listDelNode(ptr noundef, ptr noundef) local_unnamed_addr #3

; Function Attrs: nounwind sanitize_thread uwtable
define dso_local void @bioCollectDone(i32 noundef %type) local_unnamed_addr #0 {
entry:
  %idxprom = sext i32 %type to i64
  %arrayidx = getelementptr inbounds [3 x %union.pthread_mutex_t], ptr @bio_mutex, i64 0, i64 %idxprom
  %call = tail call i32 @pthread_mutex_lock(ptr noundef nonnull %arrayidx) #8
  %arrayidx2 = getelementptr inbounds [3 x ptr], ptr @bio_done, i64 0, i64 %idxprom
  %0 = load ptr, ptr %arrayidx2, align 8, !tbaa !8
  %len15 = getelementptr inbounds i8, ptr %0, i64 16
  %1 = load i64, ptr %len15, align 8, !tbaa !19
  %tobool.not16 = icmp eq i64 %1, 0
  br i1 %tobool.not16, label %while.end, label %while.body

while.body:                                       ; preds = %while.body, %entry
  %2 = phi ptr [ %5, %while.body ], [ %0, %entry ]
  %3 = load ptr, ptr %2, align 8, !tbaa !21
  %value = getelementptr inbounds i8, ptr %3, i64 16
  %4 = load ptr, ptr %value, align 8, !tbaa !22
  tail call void @free(ptr noundef %4) #8
  tail call void @listDelNode(ptr noundef nonnull %2, ptr noundef %3) #8
  %5 = load ptr, ptr %arrayidx2, align 8, !tbaa !8
  %len = getelementptr inbounds i8, ptr %5, i64 16
  %6 = load i64, ptr %len, align 8, !tbaa !19
  %tobool.not = icmp eq i64 %6, 0
  br i1 %tobool.not, label %while.end, label %while.body, !llvm.loop !24

while.end:                                        ; preds = %while.body, %entry
  %call9 = tail call i32 @pthread_mutex_unlock(ptr noundef nonnull %arrayidx) #8
  ret void
}

; Function Attrs: mustprogress nounwind willreturn allockind("free") memory(argmem: readwrite, inaccessiblemem: readwrite)
declare void @free(ptr allocptr nocapture noundef) local_unnamed_addr #5

declare void @__tsan_init()

; Function Attrs: nounwind uwtable
define internal void @tsan.module_ctor() #6 {
  call void @__tsan_init()
  ret void
}

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare void @llvm.dbg.assign(metadata, metadata, metadata, metadata, metadata, metadata) #7

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare void @llvm.dbg.value(metadata, metadata, metadata) #7

attributes #0 = { nounwind sanitize_thread uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #1 = { nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #3 = { "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #4 = { noreturn nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #5 = { mustprogress nounwind willreturn allockind("free") memory(argmem: readwrite, inaccessiblemem: readwrite) "alloc-family"="malloc" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #6 = { nounwind uwtable }
attributes #7 = { nocallback nofree nosync nounwind speculatable willreturn memory(none) }
attributes #8 = { nounwind }
attributes #9 = { noreturn nounwind }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6}
!llvm.ident = !{!7}

!0 = !{i32 7, !"Dwarf Version", i32 5}
!1 = !{i32 2, !"Debug Info Version", i32 3}
!2 = !{i32 1, !"wchar_size", i32 4}
!3 = !{i32 8, !"PIC Level", i32 2}
!4 = !{i32 7, !"PIE Level", i32 2}
!5 = !{i32 7, !"uwtable", i32 2}
!6 = !{i32 7, !"debug-info-assignment-tracking", i1 true}
!7 = !{!"clang"}
!8 = !{!9, !9, i64 0}
!9 = !{!"any pointer", !10, i64 0}
!10 = !{!"omnipotent char", !11, i64 0}
!11 = !{!"Simple C/C++ TBAA"}
!12 = !{!13, !13, i64 0}
!13 = !{!"long long", !10, i64 0}
!14 = !{!15, !17, i64 8}
!15 = !{!"redisServer", !16, i64 0, !17, i64 8, !9, i64 16, !16, i64 24}
!16 = !{!"long", !10, i64 0}
!17 = !{!"int", !10, i64 0}
!18 = !{!15, !9, i64 16}
!19 = !{!20, !16, i64 16}
!20 = !{!"list", !9, i64 0, !9, i64 8, !16, i64 16}
!21 = !{!20, !9, i64 0}
!22 = !{!23, !9, i64 16}
!23 = !{!"listNode", !9, i64 0, !9, i64 8, !9, i64 16}
!24 = distinct !{!24, !25}
!25 = !{!"llvm.loop.mustprogress"}

;--- config.ll
source_filename = "config.c"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.redisServer = type { i64, i32, ptr, i64 }
%struct.standardConfig = type { ptr, ptr, i32 }

@.str = private unnamed_addr constant [12 x i8] c"bio-cpulist\00", align 1, !dbg !0
@server = external global %struct.redisServer, align 8
@.str.1 = private unnamed_addr constant [6 x i8] c"dirty\00", align 1, !dbg !7
@static_configs = dso_local local_unnamed_addr global [3 x %struct.standardConfig] [%struct.standardConfig { ptr @.str, ptr getelementptr (i8, ptr @server, i64 16), i32 0 }, %struct.standardConfig { ptr @.str.1, ptr getelementptr (i8, ptr @server, i64 24), i32 0 }, %struct.standardConfig zeroinitializer], align 16, !dbg !12
@spareList = external global ptr
@llvm.used = appending global [1 x ptr] [ptr @tsan.module_ctor], section "llvm.metadata"
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 0, ptr @tsan.module_ctor, ptr null }]

; Function Attrs: nofree norecurse nosync nounwind sanitize_thread memory(readwrite, inaccessiblemem: none) uwtable
define dso_local void @loadConfig(ptr noundef %v) local_unnamed_addr #0 !dbg !39 {
entry:
  tail call void @llvm.dbg.value(metadata ptr %v, metadata !43, metadata !DIExpression()), !dbg !47
  tail call void @llvm.dbg.value(metadata ptr @static_configs, metadata !44, metadata !DIExpression()), !dbg !48
  %0 = load ptr, ptr @static_configs, align 16, !dbg !49, !tbaa !51
  %tobool.not4 = icmp eq ptr %0, null, !dbg !57
  br i1 %tobool.not4, label %for.cond.cleanup, label %for.body, !dbg !57

for.cond.cleanup:                                 ; preds = %for.inc, %entry
  ret void, !dbg !58

for.body:                                         ; preds = %entry, %for.inc
  %c.05 = phi ptr [ %incdec.ptr, %for.inc ], [ @static_configs, %entry ]
  tail call void @llvm.dbg.value(metadata ptr %c.05, metadata !44, metadata !DIExpression()), !dbg !48
  %flags = getelementptr inbounds i8, ptr %c.05, i64 16, !dbg !59
  %1 = load i32, ptr %flags, align 8, !dbg !59, !tbaa !61
  %cmp = icmp eq i32 %1, 0, !dbg !62
  br i1 %cmp, label %if.then, label %for.inc, !dbg !63

if.then:                                          ; preds = %for.body
  %data = getelementptr inbounds i8, ptr %c.05, i64 8, !dbg !64
  %2 = load ptr, ptr %data, align 8, !dbg !64, !tbaa !65
  store ptr %v, ptr %2, align 8, !dbg !66, !tbaa !67
  br label %for.inc, !dbg !68

for.inc:                                          ; preds = %for.body, %if.then
  %incdec.ptr = getelementptr inbounds i8, ptr %c.05, i64 24, !dbg !69
  tail call void @llvm.dbg.value(metadata ptr %incdec.ptr, metadata !44, metadata !DIExpression()), !dbg !48
  %3 = load ptr, ptr %incdec.ptr, align 8, !dbg !49, !tbaa !51
  %tobool.not = icmp eq ptr %3, null, !dbg !57
  br i1 %tobool.not, label %for.cond.cleanup, label %for.body, !dbg !57, !llvm.loop !70
}

declare void @__tsan_init()

; Function Attrs: nounwind uwtable
define internal void @tsan.module_ctor() #1 {
  call void @__tsan_init()
  ret void
}

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare void @llvm.dbg.value(metadata, metadata, metadata) #2

attributes #0 = { nofree norecurse nosync nounwind sanitize_thread memory(readwrite, inaccessiblemem: none) uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #1 = { nounwind uwtable }
attributes #2 = { nocallback nofree nosync nounwind speculatable willreturn memory(none) }

!llvm.dbg.cu = !{!14}
!llvm.module.flags = !{!31, !32, !33, !34, !35, !36, !37}
!llvm.ident = !{!38}

!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(scope: null, file: !2, line: 5, type: !3, isLocal: true, isDefinition: true)
!2 = !DIFile(filename: "config.c", directory: "/model", checksumkind: CSK_MD5, checksum: "95afdf2b0d9137d77e7908ba923d44b2")
!3 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 96, elements: !5)
!4 = !DIBasicType(name: "char", size: 8, encoding: DW_ATE_signed_char)
!5 = !{!6}
!6 = !DISubrange(count: 12)
!7 = !DIGlobalVariableExpression(var: !8, expr: !DIExpression())
!8 = distinct !DIGlobalVariable(scope: null, file: !2, line: 6, type: !9, isLocal: true, isDefinition: true)
!9 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 48, elements: !10)
!10 = !{!11}
!11 = !DISubrange(count: 6)
!12 = !DIGlobalVariableExpression(var: !13, expr: !DIExpression())
!13 = distinct !DIGlobalVariable(name: "static_configs", scope: !14, file: !2, line: 4, type: !21, isLocal: false, isDefinition: true)
!14 = distinct !DICompileUnit(language: DW_LANG_C11, file: !2, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, retainedTypes: !15, globals: !20, splitDebugInlining: false, nameTableKind: None)
!15 = !{!16, !17}
!16 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!17 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !18, size: 64)
!18 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !19, size: 64)
!19 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !4)
!20 = !{!0, !7, !12}
!21 = !DICompositeType(tag: DW_TAG_array_type, baseType: !22, size: 576, elements: !29)
!22 = !DIDerivedType(tag: DW_TAG_typedef, name: "standardConfig", file: !2, line: 3, baseType: !23)
!23 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "standardConfig", file: !2, line: 3, size: 192, elements: !24)
!24 = !{!25, !26, !27}
!25 = !DIDerivedType(tag: DW_TAG_member, name: "name", scope: !23, file: !2, line: 3, baseType: !18, size: 64)
!26 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !23, file: !2, line: 3, baseType: !16, size: 64, offset: 64)
!27 = !DIDerivedType(tag: DW_TAG_member, name: "flags", scope: !23, file: !2, line: 3, baseType: !28, size: 32, offset: 128)
!28 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!29 = !{!30}
!30 = !DISubrange(count: 3)
!31 = !{i32 7, !"Dwarf Version", i32 5}
!32 = !{i32 2, !"Debug Info Version", i32 3}
!33 = !{i32 1, !"wchar_size", i32 4}
!34 = !{i32 8, !"PIC Level", i32 2}
!35 = !{i32 7, !"PIE Level", i32 2}
!36 = !{i32 7, !"uwtable", i32 2}
!37 = !{i32 7, !"debug-info-assignment-tracking", i1 true}
!38 = !{!"clang"}
!39 = distinct !DISubprogram(name: "loadConfig", scope: !2, file: !2, line: 8, type: !40, scopeLine: 8, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !14, retainedNodes: !42)
!40 = !DISubroutineType(types: !41)
!41 = !{null, !18}
!42 = !{!43, !44}
!43 = !DILocalVariable(name: "v", arg: 1, scope: !39, file: !2, line: 8, type: !18)
!44 = !DILocalVariable(name: "c", scope: !45, file: !2, line: 9, type: !46)
!45 = distinct !DILexicalBlock(scope: !39, file: !2, line: 9, column: 3)
!46 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !22, size: 64)
!47 = !DILocation(line: 0, scope: !39)
!48 = !DILocation(line: 0, scope: !45)
!49 = !DILocation(line: 9, column: 47, scope: !50)
!50 = distinct !DILexicalBlock(scope: !45, file: !2, line: 9, column: 3)
!51 = !{!52, !53, i64 0}
!52 = !{!"standardConfig", !53, i64 0, !53, i64 8, !56, i64 16}
!53 = !{!"any pointer", !54, i64 0}
!54 = !{!"omnipotent char", !55, i64 0}
!55 = !{!"Simple C/C++ TBAA"}
!56 = !{!"int", !54, i64 0}
!57 = !DILocation(line: 9, column: 3, scope: !45)
!58 = !DILocation(line: 12, column: 1, scope: !39)
!59 = !DILocation(line: 10, column: 12, scope: !60)
!60 = distinct !DILexicalBlock(scope: !50, file: !2, line: 10, column: 9)
!61 = !{!52, !56, i64 16}
!62 = !DILocation(line: 10, column: 18, scope: !60)
!63 = !DILocation(line: 10, column: 9, scope: !50)
!64 = !DILocation(line: 11, column: 26, scope: !60)
!65 = !{!52, !53, i64 8}
!66 = !DILocation(line: 11, column: 31, scope: !60)
!67 = !{!53, !53, i64 0}
!68 = !DILocation(line: 11, column: 7, scope: !60)
!69 = !DILocation(line: 9, column: 54, scope: !50)
!70 = distinct !{!70, !57, !71, !72}
!71 = !DILocation(line: 11, column: 33, scope: !45)
!72 = !{!"llvm.loop.mustprogress"}
