; Dominance elimination reads the library-facts table (TsanLibFacts.def) for
; a declaration TLI does not know: strverscmp is sync-free by its row, so the
; store it separates from a dominating one is elided. Twins, each keeping both
; stores: the switch off (-tsan-lib-facts=false), a name with no row, the
; name with another prototype, and a definition of the name in the program,
; judged by its body.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/a.ll -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -S | FileCheck %s --check-prefixes=CHECK,ON
; RUN: opt < %t/a.ll -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -tsan-lib-facts=false -S | FileCheck %s --check-prefixes=CHECK,OFF
; RUN: opt < %t/b.ll -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -S | FileCheck %s --check-prefix=PROTO
; RUN: opt < %t/c.ll -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -S | FileCheck %s --check-prefix=DEFINED

; CHECK-LABEL: @across_table_sync_free
; In removal mode the dominating store covers the elided one, so it calls the
; _keep entry (keep-on-race covers, audit A38).
; ON:          call void @__tsan_write4_keep(ptr @x)
; ON-NOT:      call void @__tsan_write4{{(_keep)?}}(ptr @x)
; OFF-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:       ret void
; CHECK-LABEL: @across_unknown_name
; CHECK-COUNT-2: call void @__tsan_write4(ptr @x)
; CHECK:       ret void
; PROTO-LABEL: @across_other_prototype
; PROTO-COUNT-2: call void @__tsan_write4(ptr @x)
; DEFINED-LABEL: @across_defined_name
; DEFINED-COUNT-2: call void @__tsan_write4(ptr @x)

;--- a.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@x = global i32 0, align 4
@s = constant [2 x i8] c"a\00"
declare i32 @strverscmp(ptr, ptr)
declare i32 @strverscmp_unlisted(ptr, ptr)
define void @across_table_sync_free(ptr %p) sanitize_thread {
  store i32 1, ptr @x, align 4
  %r = call i32 @strverscmp(ptr %p, ptr @s)
  store i32 2, ptr @x, align 4
  ret void
}
define void @across_unknown_name(ptr %p) sanitize_thread {
  store i32 1, ptr @x, align 4
  %r = call i32 @strverscmp_unlisted(ptr %p, ptr @s)
  store i32 2, ptr @x, align 4
  ret void
}

;--- b.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@x = global i32 0, align 4
declare i32 @strverscmp(ptr)
define void @across_other_prototype(ptr %p) sanitize_thread {
  store i32 1, ptr @x, align 4
  %r = call i32 @strverscmp(ptr %p)
  store i32 2, ptr @x, align 4
  ret void
}

;--- c.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@x = global i32 0, align 4
declare void @opaque()
define i32 @strverscmp(ptr %a, ptr %b) {
  call void @opaque()
  ret i32 0
}
define void @across_defined_name(ptr %p) sanitize_thread {
  store i32 1, ptr @x, align 4
  %r = call i32 @strverscmp(ptr %p, ptr %p)
  store i32 2, ptr @x, align 4
  ret void
}
