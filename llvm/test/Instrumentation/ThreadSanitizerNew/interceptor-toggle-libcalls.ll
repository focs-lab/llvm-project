; EA's interceptor toggle silences every interceptor and atomic its callee
; reaches, so it is placed only around the C library's functions, only where
; the running state is there to count on, and only where the program is known
; not to define the name itself:
; - a strlen that is a declaration the target library knows, and a memory
;   intrinsic whose libcall the module does not define (own.ll against lib.ll);
; - not in a function TSan does not instrument (@len_nosan), and not on Android,
;   where placeholder->current is never set (NONE);
; - in a per-unit compile, only for a name that the whole-program pass's list
;   says no unit defines: other.ll defines strlen, so lib.ll keeps strlen's
;   check and toggles memcpy (DEFS, SUM). With no list, only under
;   -tsan-ea-toggle-without-summary (NONE without it, LIB with it).

; RUN: rm -rf %t && split-file %s %t && mkdir -p %t/sum
; RUN: opt < %t/lib.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefix=LIB
; RUN: opt < %t/own.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-toggle-without-summary -S | FileCheck %s --check-prefix=OWN
; RUN: opt < %t/lib.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-ea-toggle-without-summary -mtriple=x86_64-unknown-linux-android -S | FileCheck %s --check-prefix=NONE
; RUN: opt < %t/lib.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s --check-prefix=NONE
; RUN: opt < %t/other.ll -passes='require<escape-analysis-global>' -tsan-use-analysis-summaries -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/sum -tsan-summary-id=lc -disable-output
; RUN: FileCheck %s --check-prefix=DEFS < %t/sum/ea_libcall_defs.txt
; RUN: opt < %t/lib.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-summary-dir=%t/sum -tsan-summary-id=lc -S | FileCheck %s --check-prefix=SUM

; DEFS:     {{^}}strlen{{$}}
; DEFS-NOT: memcpy

;--- ext.txt
# tsan-external-symbols v1

;--- other.ll
define i64 @strlen(ptr %s) nounwind {
  ret i64 0
}

define i32 @main() {
  ret i32 0
}

;--- lib.ll
declare i64 @strlen(ptr) nounwind
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

; LIB-LABEL:  define i64 @len(
; LIB:          %tsan.interceptors.off{{[0-9]*}} = add i32
; LIB:          call i64 @strlen(
; LIB:          %tsan.interceptors.on{{[0-9]*}} = sub i32
; NONE-LABEL: define i64 @len(
; NONE-NOT:     tsan.interceptors.off
; NONE:         ret i64
; SUM-LABEL:  define i64 @len(
; SUM-NOT:      tsan.interceptors.off
; SUM:          call i64 @strlen(
; SUM:          ret i64
define i64 @len() sanitize_thread {
  %b = alloca [8 x i8], align 1
  store i8 0, ptr %b, align 1
  %n = call i64 @strlen(ptr %b)
  ret i64 %n
}

; LIB-LABEL:  define void @copy(
; LIB:          %tsan.interceptors.off{{[0-9]*}} = add i32
; LIB:          call void @llvm.memcpy
; LIB:          %tsan.interceptors.on{{[0-9]*}} = sub i32
; NONE-LABEL: define void @copy(
; NONE-NOT:     tsan.interceptors.off
; NONE:         ret void
; SUM-LABEL:  define void @copy(
; SUM:          %tsan.interceptors.off{{[0-9]*}} = add i32
; SUM:          call void @llvm.memcpy
; SUM:          %tsan.interceptors.on{{[0-9]*}} = sub i32
define void @copy() sanitize_thread {
  %a = alloca [16 x i8], align 1
  %b = alloca [16 x i8], align 1
  store i8 0, ptr %b, align 1
  call void @llvm.memcpy.p0.p0.i64(ptr %a, ptr %b, i64 16, i1 false)
  ret void
}

; LIB-LABEL:  define i64 @len_nosan(
; LIB-NOT:      tsan.interceptors.off
; LIB:          ret i64
define i64 @len_nosan() {
  %b = alloca [8 x i8], align 1
  store i8 0, ptr %b, align 1
  %n = call i64 @strlen(ptr %b)
  ret i64 %n
}

;--- own.ll
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

define i64 @strlen(ptr %s) nounwind {
  ret i64 0
}

define ptr @memcpy(ptr %d, ptr %s, i64 %n) nounwind {
  ret ptr %d
}

; OWN-LABEL: define i64 @len(
; OWN-NOT:     tsan.interceptors.off
; OWN:         call i64 @strlen(
; OWN-NOT:     tsan.interceptors.on
; OWN:         ret i64
define i64 @len() sanitize_thread {
  %b = alloca [8 x i8], align 1
  store i8 0, ptr %b, align 1
  %n = call i64 @strlen(ptr %b)
  ret i64 %n
}

; OWN-LABEL: define void @copy(
; OWN-NOT:     tsan.interceptors.off
; OWN:         ret void
define void @copy() sanitize_thread {
  %a = alloca [16 x i8], align 1
  %b = alloca [16 x i8], align 1
  store i8 0, ptr %b, align 1
  call void @llvm.memcpy.p0.p0.i64(ptr %a, ptr %b, i64 16, i1 false)
  ret void
}
