; -tsan-evconf-spec's checked-field (audits A50 M2, A54 M1) and the check of a
; unit's uses of the functions its summary names (A50 L1, A54 L1/L2).
;   tok.ll   a tokenizer fills a stack array of token_s from the connection's
;            read buffer (the pointer itself, a GEP of it, NULL), and a handler
;            reads a token's value and stores it into another slot (a token
;            store of a token load, as a re-tokenization does): under
;            -tsan-whole-program the field is verified, the read through the
;            token is guarded, the hash call through a pointer takes the clone,
;            and the summary records the field with its counts
;   BADSTORE the same program storing a global into a token's value: the field
;            is dropped with a warning, nothing through a token is covered, and
;            the summary has no field line
;   EXTCALL, MEMSETARR, UNTAGGED, PTRTOINT, STOREADDR, GLOBALARR  the token
;            array passed to an external callee; cleared by a memset; written by
;            a store not tagged with the struct; turned into an integer; its
;            address stored; an array of the struct that is a global: each
;            drops the field likewise
;   unit.ll  a per-unit compile takes the field from the summary only if its own
;            module keeps it: unit.ll hands its token array to an external
;            callee and drops it (with a warning, or as a fatal error under
;            -tsan-summary-mismatch-fatal), so its hash call is not dispatched;
;            unit2.ll fills its tokens in a function of its own, keeps it, and
;            dispatches; neither takes it from a summary without the field
;            line. unit3.ll fills them in a defined function of external
;            linkage: per unit its other callers may be anywhere, so the object
;            its parameter points to is not known to be on this unit's stack
;            and the field is dropped, while the same module as a whole
;            program keeps it.
;            unit4.ll stores a global into a token's value: dropped
;   caller.ll  a unit that passes an uncovered pointer to a parameter the
;            summary says every call passes a covered one, and takes the address
;            of that function: each references an undefined symbol from a used
;            array, so the link fails; a covered call beside them adds nothing.
;            The check runs without -tsan-evconf-args too, and under
;            -tsan-summary-mismatch-fatal the compile fails instead.
;   caller2.ll  the same function called through a variadic declaration: the
;            call is checked by operand position all the same

; RUN: rm -rf %t && split-file %s %t && mkdir -p %t/sum %t/sumbad
; RUN: opt < %t/tok.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=TOK
; RUN: FileCheck %s --check-prefix=SUM < %t/sum/evconf_summary.txt
; RUN: sed 's/^; BADSTORE //' %t/tok.ll > %t/tokbad.ll
; RUN: opt < %t/tokbad.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sumbad -tsan-summary-id=t1 -S 2>%t/badwarn.txt | FileCheck %s --check-prefix=BAD
; RUN: FileCheck %s --check-prefix=BADWARN < %t/badwarn.txt
; RUN: FileCheck %s --check-prefix=NOFIELD < %t/sumbad/evconf_summary.txt
; RUN: sed 's/^; EXTCALL //' %t/tok.ll > %t/v-ext.ll
; RUN: mkdir -p %t/s-ext && opt < %t/v-ext.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s-ext -tsan-summary-id=t1 -S 2>%t/w-ext.txt | FileCheck %s --check-prefix=BAD
; RUN: FileCheck %s --check-prefix=CALLWARN < %t/w-ext.txt
; RUN: FileCheck %s --check-prefix=NOFIELD < %t/s-ext/evconf_summary.txt
; RUN: sed 's/^; MEMSETARR //' %t/tok.ll > %t/v-mem.ll
; RUN: mkdir -p %t/s-mem && opt < %t/v-mem.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s-mem -tsan-summary-id=t1 -S 2>%t/w-mem.txt | FileCheck %s --check-prefix=BAD
; RUN: FileCheck %s --check-prefix=CALLWARN < %t/w-mem.txt
; RUN: FileCheck %s --check-prefix=NOFIELD < %t/s-mem/evconf_summary.txt
; RUN: sed 's/^; UNTAGGED //' %t/tok.ll > %t/v-unt.ll
; RUN: mkdir -p %t/s-unt && opt < %t/v-unt.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s-unt -tsan-summary-id=t1 -S 2>%t/w-unt.txt | FileCheck %s --check-prefix=BAD
; RUN: FileCheck %s --check-prefix=STOREWARN < %t/w-unt.txt
; RUN: FileCheck %s --check-prefix=NOFIELD < %t/s-unt/evconf_summary.txt
; RUN: sed 's/^; PTRTOINT //' %t/tok.ll > %t/v-p2i.ll
; RUN: mkdir -p %t/s-p2i && opt < %t/v-p2i.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s-p2i -tsan-summary-id=t1 -S 2>%t/w-p2i.txt | FileCheck %s --check-prefix=BAD
; RUN: FileCheck %s --check-prefix=USEWARN < %t/w-p2i.txt
; RUN: FileCheck %s --check-prefix=NOFIELD < %t/s-p2i/evconf_summary.txt
; RUN: sed 's/^; STOREADDR //' %t/tok.ll > %t/v-sta.ll
; RUN: mkdir -p %t/s-sta && opt < %t/v-sta.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s-sta -tsan-summary-id=t1 -S 2>%t/w-sta.txt | FileCheck %s --check-prefix=BAD
; RUN: FileCheck %s --check-prefix=STOREWARN < %t/w-sta.txt
; RUN: FileCheck %s --check-prefix=NOFIELD < %t/s-sta/evconf_summary.txt
; RUN: sed 's/^; GLOBALARR //' %t/tok.ll > %t/v-glo.ll
; RUN: mkdir -p %t/s-glo && opt < %t/v-glo.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s-glo -tsan-summary-id=t1 -S 2>%t/w-glo.txt | FileCheck %s --check-prefix=BAD
; RUN: FileCheck %s --check-prefix=STACKWARN < %t/w-glo.txt
; RUN: FileCheck %s --check-prefix=NOFIELD < %t/s-glo/evconf_summary.txt
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>%t/unitwarn.txt | FileCheck %s --check-prefix=UNIT
; RUN: FileCheck %s --check-prefix=UNITWARN < %t/unitwarn.txt
; RUN: opt < %t/unit2.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>%t/unit2warn.txt | FileCheck %s --check-prefix=UNIT2
; RUN: FileCheck %s --check-prefix=NOWARN --allow-empty < %t/unit2warn.txt
; RUN: opt < %t/unit2.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-summary-dir=%t/sumbad -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=UNITBAD
; RUN: not opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -tsan-summary-mismatch-fatal -disable-output 2>&1 | FileCheck %s --check-prefix=UNITFATAL
; RUN: opt < %t/unit3.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>%t/unit3warn.txt | FileCheck %s --check-prefix=UNIT3
; RUN: FileCheck %s --check-prefix=UNIT3WARN < %t/unit3warn.txt
; RUN: mkdir -p %t/s-u3 && opt < %t/unit3.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s-u3 -tsan-summary-id=t1 -S | FileCheck %s --check-prefix=UNIT3WP
; RUN: opt < %t/unit4.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>%t/unit4warn.txt | FileCheck %s --check-prefix=UNIT4
; RUN: FileCheck %s --check-prefix=UNIT4WARN < %t/unit4warn.txt
; RUN: opt < %t/caller.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-evconf-args -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>%t/l1warn.txt | FileCheck %s --check-prefix=L1
; RUN: FileCheck %s --check-prefix=L1WARN < %t/l1warn.txt
; RUN: opt < %t/caller.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>/dev/null | FileCheck %s --check-prefix=L1
; RUN: not opt < %t/caller.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -tsan-summary-mismatch-fatal -disable-output 2>&1 | FileCheck %s --check-prefix=L1FATAL
; RUN: opt < %t/caller2.ll -passes='module(tsan-module),function(tsan)' -tsan-evconf-spec=%t/spec.txt -tsan-summary-dir=%t/sum -tsan-summary-id=t1 -S 2>%t/l1var.txt | FileCheck %s --check-prefix=L1VAR
; RUN: FileCheck %s --check-prefix=L1VARWARN < %t/l1var.txt

; TOK-LABEL: define internal void @get_cmd(
; TOK:       load atomic i32, ptr @__tsan_evconf_latch acquire
; TOK:       call void @__tsan_read1(ptr %k)
; TOK:       %tsan.evconf.is = icmp eq ptr %fp, @hashfn
; TOK:       {{call|invoke}} i32 @hashfn.evconf0.{{[0-9A-F]+}}(ptr %k, i64 4)
; TOK:       {{call|invoke}} i32 %fp(ptr %k, i64 4)

; SUM:      evconf-spec {{[0-9A-F]+}}
; SUM-NEXT: evconf-field token_s 0 stores=4 objects=1
; SUM:      consume 0 00112233445566778899aabbccddeeff

; BAD-LABEL: define internal void @get_cmd(
; BAD-NOT:   __tsan_evconf_latch
; BAD-NOT:   tsan.evconf.is
; BAD:       call void @__tsan_read1(ptr %k)
; BAD:       {{call|invoke}} i32 %fp(ptr %k, i64 4)
; BADWARN: warning: -tsan-evconf-spec: checked-field 0 of token_s is not covered in this program: a store in handler stores a pointer that is not covered
; CALLWARN: warning: -tsan-evconf-spec: checked-field 0 of token_s is not covered in this program: in handler, an object holding the struct is passed to a call that may write it
; STOREWARN: warning: -tsan-evconf-spec: checked-field 0 of token_s is not covered in this program: in handler, a store not tagged with the struct writes an object holding it, or its address is stored
; USEWARN: warning: -tsan-evconf-spec: checked-field 0 of token_s is not covered in this program: in handler, an object holding the struct is used by an instruction that may let it be written
; STACKWARN: warning: -tsan-evconf-spec: checked-field 0 of token_s is not covered in this program: an object holding the struct is not a stack object
; NOFIELD-NOT: evconf-field

; UNIT-LABEL: define void @unit_handler(
; UNIT-NOT:   __tsan_evconf_latch
; UNIT-NOT:   tsan.evconf.is
; UNIT:       call void @__tsan_read1(ptr %k)
; UNIT-NOT:   tsan.evconf.is
; UNIT:       {{call|invoke}} i32 %fp(ptr %k, i64 4)
; UNITFATAL: LLVM ERROR: evconf_summary.txt: checked-field 0 of token_s is not covered in this unit: in unit_handler, an object holding the struct is passed to a call that may write it
; UNITWARN: warning: -tsan-evconf-spec: checked-field 0 of token_s from the summary is not covered in this unit: in unit_handler, an object holding the struct is passed to a call that may write it
; UNIT2-LABEL: define void @unit2_handler(
; UNIT2:       load atomic i32, ptr @__tsan_evconf_latch acquire
; UNIT2:       call void @__tsan_read1(ptr %k)
; UNIT2:       %tsan.evconf.is = icmp eq ptr %fp, @hashfn
; UNIT2:       %tsan.evconf.linked = icmp ne ptr @hashfn.evconf0.{{[0-9A-F]+}}, null
; NOWARN-NOT: warning
; UNITBAD-LABEL: define void @unit2_handler(
; UNITBAD-NOT:   __tsan_evconf_latch
; UNITBAD:       call void @__tsan_read1(ptr %k)

; UNIT3-LABEL: define void @unit3_handler(
; UNIT3-NOT:   __tsan_evconf_latch
; UNIT3:       call void @__tsan_read1(ptr %k)
; UNIT3WARN: warning: -tsan-evconf-spec: checked-field 0 of token_s from the summary is not covered in this unit: an object holding the struct is not a stack object
; UNIT3WP-LABEL: define void @unit3_handler(
; UNIT3WP:       load atomic i32, ptr @__tsan_evconf_latch acquire
; UNIT3WP:       call void @__tsan_read1(ptr %k)
; UNIT4-LABEL: define void @unit4_handler(
; UNIT4-NOT:   __tsan_evconf_latch
; UNIT4:       call void @__tsan_read1(ptr %k)
; UNIT4WARN: warning: -tsan-evconf-spec: checked-field 0 of token_s from the summary is not covered in this unit: a store in fill_bad stores a pointer that is not covered

; L1: @__tsan_evconf_summary_mismatch.consume.0 = external constant i8
; L1: @__tsan_evconf_summary_mismatch.consume.addr = external constant i8
; L1: @__tsan_evconf_summary_checks = private constant [2 x ptr] [ptr @__tsan_evconf_summary_mismatch.consume.0, ptr @__tsan_evconf_summary_mismatch.consume.addr]
; L1: @llvm.used = appending global [{{[0-9]+}} x ptr] [{{.*}}ptr @__tsan_evconf_summary_checks
; L1WARN-NOT: good_caller
; L1WARN: warning: evconf_summary.txt: it says every call of consume passes a covered argument 0, but a call in bad_caller does not; the link fails on __tsan_evconf_summary_mismatch.consume.0
; L1WARN: warning: evconf_summary.txt: it names parameters of consume, whose address this unit takes; the link fails on __tsan_evconf_summary_mismatch.consume.addr
; L1WARN-NOT: good_caller
; L1FATAL: LLVM ERROR: evconf_summary.txt: it says every call of consume passes a covered argument 0, but a call in bad_caller does not
; L1VAR: @__tsan_evconf_summary_mismatch.consume.0 = external constant i8
; L1VAR: @__tsan_evconf_summary_checks = private constant [1 x ptr] [ptr @__tsan_evconf_summary_mismatch.consume.0]
; L1VARWARN: warning: evconf_summary.txt: it says every call of consume passes a covered argument 0, but a call in vararg_caller does not; the link fails on __tsan_evconf_summary_mismatch.consume.0

;--- spec.txt
struct conn
field 168
struct token_s
checked-field 0
latch lend_fn
covered-arg hashfn 0

;--- ext.txt
# tsan-external-symbols v1

;--- tok.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.token_s = type { ptr, i64 }

@hash = global ptr null
@shared = global [16 x i8] zeroinitializer
@sink64 = global i64 0
@gtokptr = global ptr null
@gtokens = global [4 x %struct.token_s] zeroinitializer

declare void @ext(ptr)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)

define i32 @hashfn(ptr %key, i64 %n) sanitize_thread {
  %v = load i8, ptr %key, align 1, !tbaa !5
  %r = zext i8 %v to i32
  ret i32 %r
}

define internal void @tokenize(ptr %cmd, ptr %tokens) sanitize_thread {
  store ptr %cmd, ptr %tokens, align 8, !tbaa !22
  %l0 = getelementptr inbounds i8, ptr %tokens, i64 8
  store i64 4, ptr %l0, align 8, !tbaa !23
  %t1 = getelementptr inbounds %struct.token_s, ptr %tokens, i64 1
  %c4 = getelementptr inbounds i8, ptr %cmd, i64 4
  store ptr %c4, ptr %t1, align 8, !tbaa !22
  %t2 = getelementptr inbounds %struct.token_s, ptr %tokens, i64 2
  store ptr null, ptr %t2, align 8, !tbaa !22
  ret void
}

define internal void @get_cmd(ptr %tokens) sanitize_thread {
  %k = load ptr, ptr %tokens, align 8, !tbaa !22
  %b = load i8, ptr %k, align 1, !tbaa !5
  %t3 = getelementptr inbounds %struct.token_s, ptr %tokens, i64 3
  store ptr %k, ptr %t3, align 8, !tbaa !22
  %fp = load ptr, ptr @hash, align 8, !tbaa !11
  %h = call i32 %fp(ptr %k, i64 4)
  ret void
}

define void @consume(ptr %p) sanitize_thread !dbg !42 {
  %v = load i8, ptr %p, align 1, !tbaa !5
  ret void
}

define void @handler(ptr %c) sanitize_thread {
  %tokens = alloca [4 x %struct.token_s], align 16
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  call void @tokenize(ptr %rb, ptr %tokens)
; BADSTORE %t3 = getelementptr inbounds %struct.token_s, ptr %tokens, i64 3
; BADSTORE store ptr @shared, ptr %t3, align 8, !tbaa !22
; EXTCALL call void @ext(ptr %tokens)
; MEMSETARR call void @llvm.memset.p0.i64(ptr %tokens, i8 0, i64 64, i1 false)
; UNTAGGED %t3u = getelementptr inbounds %struct.token_s, ptr %tokens, i64 3
; UNTAGGED store ptr %rb, ptr %t3u, align 8
; PTRTOINT %pi = ptrtoint ptr %tokens to i64
; PTRTOINT store i64 %pi, ptr @sink64, align 8
; STOREADDR store ptr %tokens, ptr @gtokptr, align 8
  call void @get_cmd(ptr %tokens)
  call void @consume(ptr %rb)
  ret void
}

; GLOBALARR define void @gread() sanitize_thread {
; GLOBALARR   %v = load ptr, ptr @gtokens, align 8, !tbaa !22
; GLOBALARR   ret void
; GLOBALARR }

define void @lend_fn() sanitize_thread {
  ret void
}

!llvm.dbg.cu = !{!40}
!llvm.module.flags = !{!43}
!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168}
!4 = !{!3, !2, i64 168}
!5 = !{!1, !1, i64 0}
!11 = !{!2, !2, i64 0}
!20 = !{!"token_s", !2, i64 0, !21, i64 8}
!21 = !{!"long", !1, i64 0}
!22 = !{!20, !2, i64 0}
!23 = !{!20, !21, i64 8}
!40 = distinct !DICompileUnit(language: DW_LANG_C11, file: !41, emissionKind: FullDebug)
!41 = !DIFile(filename: "t.c", directory: "/t", checksumkind: CSK_MD5, checksum: "00112233445566778899aabbccddeeff")
!42 = distinct !DISubprogram(name: "consume", scope: !41, file: !41, unit: !40, spFlags: DISPFlagDefinition)
!43 = !{i32 2, !"Debug Info Version", i32 3}

;--- unit.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.token_s = type { ptr, i64 }

@hash = external global ptr

declare void @fill(ptr)

define void @unit_handler() sanitize_thread {
  %tokens = alloca [2 x %struct.token_s], align 16
  call void @fill(ptr %tokens)
  %k = load ptr, ptr %tokens, align 8, !tbaa !22
  %b = load i8, ptr %k, align 1, !tbaa !5
  %fp = load ptr, ptr @hash, align 8, !tbaa !11
  %h = call i32 %fp(ptr %k, i64 4)
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!5 = !{!1, !1, i64 0}
!11 = !{!2, !2, i64 0}
!20 = !{!"token_s", !2, i64 0, !21, i64 8}
!21 = !{!"long", !1, i64 0}
!22 = !{!20, !2, i64 0}

;--- unit2.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.token_s = type { ptr, i64 }

define internal void @fill_local(ptr %tokens, ptr %c) {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  store ptr %rb, ptr %tokens, align 8, !tbaa !22
  ret void
}

@hash = external global ptr

define void @unit2_handler(ptr %c) sanitize_thread {
  %tokens = alloca [2 x %struct.token_s], align 16
  call void @fill_local(ptr %tokens, ptr %c)
  %k = load ptr, ptr %tokens, align 8, !tbaa !22
  %b = load i8, ptr %k, align 1, !tbaa !5
  %fp = load ptr, ptr @hash, align 8, !tbaa !11
  %h = call i32 %fp(ptr %k, i64 4)
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168}
!4 = !{!3, !2, i64 168}
!5 = !{!1, !1, i64 0}
!11 = !{!2, !2, i64 0}
!20 = !{!"token_s", !2, i64 0, !21, i64 8}
!21 = !{!"long", !1, i64 0}
!22 = !{!20, !2, i64 0}

;--- unit3.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.token_s = type { ptr, i64 }

define void @fill_ext(ptr %tokens, ptr %c) {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  store ptr %rb, ptr %tokens, align 8, !tbaa !22
  ret void
}

define void @unit3_handler(ptr %c) sanitize_thread {
  %tokens = alloca [2 x %struct.token_s], align 16
  call void @fill_ext(ptr %tokens, ptr %c)
  %k = load ptr, ptr %tokens, align 8, !tbaa !22
  %b = load i8, ptr %k, align 1, !tbaa !5
  ret void
}

define void @lend_fn() sanitize_thread {
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168}
!4 = !{!3, !2, i64 168}
!5 = !{!1, !1, i64 0}
!20 = !{!"token_s", !2, i64 0, !21, i64 8}
!21 = !{!"long", !1, i64 0}
!22 = !{!20, !2, i64 0}

;--- unit4.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.token_s = type { ptr, i64 }

@shared = global [16 x i8] zeroinitializer

define internal void @fill_bad(ptr %tokens) {
  store ptr @shared, ptr %tokens, align 8, !tbaa !22
  ret void
}

define void @unit4_handler() sanitize_thread {
  %tokens = alloca [2 x %struct.token_s], align 16
  call void @fill_bad(ptr %tokens)
  %k = load ptr, ptr %tokens, align 8, !tbaa !22
  %b = load i8, ptr %k, align 1, !tbaa !5
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!5 = !{!1, !1, i64 0}
!20 = !{!"token_s", !2, i64 0, !21, i64 8}
!21 = !{!"long", !1, i64 0}
!22 = !{!20, !2, i64 0}

;--- caller.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global [8 x i8] zeroinitializer
@slot = global ptr null

declare void @consume(ptr)

define void @good_caller(ptr %c) sanitize_thread {
  %rb = load ptr, ptr %c, align 8, !tbaa !4
  call void @consume(ptr %rb)
  ret void
}

define void @bad_caller() sanitize_thread {
  call void @consume(ptr @g)
  ret void
}

define void @take_addr() sanitize_thread {
  store ptr @consume, ptr @slot, align 8
  ret void
}

!0 = !{!"Simple C/C++ TBAA"}
!1 = !{!"omnipotent char", !0, i64 0}
!2 = !{!"any pointer", !1, i64 0}
!3 = !{!"conn", !2, i64 0, !2, i64 168}
!4 = !{!3, !2, i64 168}

;--- caller2.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global [8 x i8] zeroinitializer

declare void @consume(...)

define void @vararg_caller() sanitize_thread {
  call void (ptr, ...) @consume(ptr @g)
  ret void
}
