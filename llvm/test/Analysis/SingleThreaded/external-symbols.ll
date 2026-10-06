; -tsan-whole-program takes external linkage alone to mean nothing: in the
; linked program every caller and every access is in the IR. A plugin, UDF or
; module loaded at run time can still name an exported symbol. The names listed
; in -tsan-external-symbols (the plugins' imports; raw `nm -D` output works)
; keep "unknown callers" and "unknown accesses" (A12's plugin exception). Here
; @exported_fn and @exported_gv are listed: the function is multi-threaded and
; the global not read-only. Their unlisted twins @other_fn and @other_gv are
; single-threaded and read-only, as without the list. A list that cannot be read
; is an error, not an empty list, and so is a line in any format but a bare
; name or nm's default one. -tsan-whole-program needs a list, and a list starts
; with the line "# tsan-external-symbols v1": a program nothing outside names
; gives that line alone (none.txt), so no list, an empty file (a failed
; `nm -D > list`) and a list without the line are errors too.

; RUN: rm -rf %t && mkdir -p %t && split-file %s %t
; RUN: opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%t/syms.txt 2>&1 | FileCheck %s --check-prefix=LISTED
; RUN: opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%t/none.txt 2>&1 | FileCheck %s --check-prefix=WP
; RUN: not opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program 2>&1 | FileCheck %s --check-prefix=NOLIST
; RUN: not opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%t/missing.txt 2>&1 | FileCheck %s --check-prefix=MISSING
; RUN: not opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%t 2>&1 | FileCheck %s --check-prefix=DIR
; RUN: not opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%t/demangled.txt 2>&1 | FileCheck %s --check-prefix=BADLINE
; RUN: not opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%t/noheader.txt 2>&1 | FileCheck %s --check-prefix=NOHEADER
; RUN: not opt < %t/m.ll -passes='print<single-threaded>' -disable-output -tsan-whole-program -tsan-external-symbols=%t/empty.txt 2>&1 | FileCheck %s --check-prefix=EMPTY

; LISTED-LABEL: Multi-Threaded Functions
; LISTED-DAG:   {{^  exported_fn$}}
; LISTED-LABEL: Single-Threaded Functions
; LISTED-DAG:   {{^  other_fn$}}
; LISTED-LABEL: Read-Only Globals
; LISTED-NOT:   exported_gv
; LISTED:       {{^  other_gv$}}
; LISTED-NOT:   exported_gv

; WP-LABEL: Single-Threaded Functions
; WP-DAG:   {{^  exported_fn$}}
; WP-DAG:   {{^  other_fn$}}
; WP-LABEL: Read-Only Globals
; WP-DAG:   {{^  exported_gv$}}
; WP-DAG:   {{^  other_gv$}}

; MISSING: -tsan-external-symbols file '{{.*}}missing.txt'
; DIR: -tsan-external-symbols file '{{.*}}'
; BADLINE: cannot read line '0000000000001130 T foo(int)'
; NOLIST: -tsan-whole-program needs -tsan-external-symbols
; NOHEADER: -tsan-external-symbols file '{{.*}}noheader.txt': the first line must be '# tsan-external-symbols v1'
; EMPTY: -tsan-external-symbols file '{{.*}}empty.txt': empty;

;--- syms.txt
# tsan-external-symbols v1
# plugin imports, as nm -D prints them: the name is the last field; a
# version suffix is dropped
0000000000001130 T exported_fn
0000000000004010 D exported_gv@@VERS_1

;--- none.txt
# tsan-external-symbols v1

;--- noheader.txt
exported_fn

;--- empty.txt
;--- demangled.txt
# tsan-external-symbols v1
0000000000001130 T foo(int)

;--- m.ll
@exported_gv = global i32 0, align 4
@other_gv = global i32 0, align 4
declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define void @exported_fn() {
  ret void
}

define void @other_fn() {
  ret void
}

define internal ptr @worker(ptr %a) {
  %v = load i32, ptr @exported_gv, align 4
  %w = load i32, ptr @other_gv, align 4
  ret ptr null
}

define i32 @main() {
  %t = alloca i64, align 8
  store i32 1, ptr @exported_gv, align 4
  store i32 1, ptr @other_gv, align 4
  call void @exported_fn()
  call void @other_fn()
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret i32 0
}
