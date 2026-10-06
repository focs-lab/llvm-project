; The escape analysis reads the library-facts table (TsanLibFacts.def) for a
; declaration TLI does not know:
; - PureReader exempts a call from the publication rule, and NoEscArgs says
;   the argument is not retained: strverscmp leaves a local local;
; - a row that is not a pure reader is still published (explicit_bzero);
; - StoresSrc/StoresDst are the store *end = s (__isoc23_strtol);
; - RetInto continues the object through the result (rawmemchr).
; Every case also runs with the switch off, where the call is an unknown
; declaration and the local escapes; b.ll gives strverscmp another
; prototype, which no row matches.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/a.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %t/a.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -tsan-lib-facts=false -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/b.ll -passes='module(tsan-module),function(tsan)' -tsan-use-escape-analysis-global -S | FileCheck %s --check-prefix=PROTO

; CHECK-LABEL: @pure_reader_local
; ON-NOT:      call void @__tsan_write4(ptr %l)
; OFF:         call void @__tsan_write4(ptr %l)
; CHECK:       ret void
; CHECK-LABEL: @not_pure_reader_published
; CHECK:       call void @__tsan_write4(ptr %l)
; CHECK-LABEL: @stores_end_published
; CHECK:       store ptr %e, ptr @g
; CHECK:       call void @__tsan_write1(ptr %b)
; CHECK-LABEL: @stores_end_private
; ON-NOT:      call void @__tsan_write1(ptr %b)
; OFF:         call void @__tsan_write1(ptr %b)
; CHECK:       ret void
; CHECK-LABEL: @retinto_published
; CHECK:       store ptr %r, ptr @g
; CHECK:       call void @__tsan_write1(ptr %b)
; CHECK-LABEL: @retinto_private
; ON-NOT:      call void @__tsan_write1(ptr %b)
; OFF:         call void @__tsan_write1(ptr %b)
; CHECK:       ret void
; PROTO-LABEL: @other_prototype
; PROTO:       call void @__tsan_write4(ptr %l)

;--- a.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@g = global ptr null, align 8
@s = constant [2 x i8] c"a\00"
declare i32 @strverscmp(ptr, ptr) nounwind
declare void @explicit_bzero(ptr, i64) nounwind
declare i64 @__isoc23_strtol(ptr, ptr, i32) nounwind
declare ptr @rawmemchr(ptr, i32) nounwind
declare void @use(i1) nounwind

define void @pure_reader_local() sanitize_thread {
  %l = alloca i32, align 4
  %r = call i32 @strverscmp(ptr %l, ptr @s)
  store i32 1, ptr %l, align 4
  ret void
}

define void @not_pure_reader_published() sanitize_thread {
  %l = alloca i32, align 4
  call void @explicit_bzero(ptr %l, i64 4)
  store i32 1, ptr %l, align 4
  ret void
}

define void @stores_end_published() sanitize_thread {
  %b = alloca [8 x i8], align 1
  %endp = alloca ptr, align 8
  %v = call i64 @__isoc23_strtol(ptr %b, ptr %endp, i32 10)
  %e = load ptr, ptr %endp, align 8
  store ptr %e, ptr @g, align 8
  store i8 1, ptr %b, align 1
  ret void
}

define void @stores_end_private() sanitize_thread {
  %b = alloca [8 x i8], align 1
  %endp = alloca ptr, align 8
  %v = call i64 @__isoc23_strtol(ptr %b, ptr %endp, i32 10)
  %e = load ptr, ptr %endp, align 8
  %c = icmp eq ptr %e, %b
  call void @use(i1 %c)
  store i8 1, ptr %b, align 1
  ret void
}

define void @retinto_published() sanitize_thread {
  %b = alloca [8 x i8], align 1
  %r = call ptr @rawmemchr(ptr %b, i32 0)
  store ptr %r, ptr @g, align 8
  store i8 1, ptr %b, align 1
  ret void
}

define void @retinto_private() sanitize_thread {
  %b = alloca [8 x i8], align 1
  %r = call ptr @rawmemchr(ptr %b, i32 0)
  %c = icmp eq ptr %r, %b
  call void @use(i1 %c)
  store i8 1, ptr %b, align 1
  ret void
}

;--- b.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@s = constant [2 x i8] c"a\00"
declare i32 @strverscmp(ptr) nounwind
define void @other_prototype() sanitize_thread {
  %l = alloca i32, align 4
  %r = call i32 @strverscmp(ptr %l)
  store i32 1, ptr %l, align 4
  ret void
}
