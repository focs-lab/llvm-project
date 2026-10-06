; Shape 31 for STC: a local function that is not address-taken and is called
; only from main's single-threaded prefix is single-threaded -- unless code
; this unit's IR does not show can call it: assembler text naming it, an
; alias with external linkage, or its explicit section's bounds. @helper is
; the positive control.

; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = internal global i32 0, align 4

declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define internal void @helper() {
  store i32 1, ptr @g, align 4
  ret void
}
define internal void @helper_asm() {
  store i32 2, ptr @g, align 4
  ret void
}
define internal void @helper_al() {
  store i32 3, ptr @g, align 4
  ret void
}
@helper_al_alias = alias void (), ptr @helper_al
define internal void @helper_sec() section "app_text" {
  store i32 4, ptr @g, align 4
  ret void
}

define internal void @names_by_asm() {
  call void asm sideeffect "call helper_asm", "~{dirflag},~{fpsr},~{flags}"()
  ret void
}

define internal ptr @worker(ptr %arg) {
  ret ptr null
}

define i32 @main() {
  call void @helper()
  call void @helper_asm()
  call void @helper_al()
  call void @helper_sec()
  %t = alloca i64, align 8
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret i32 0
}

; CHECK-LABEL: Multi-Threaded Functions
; CHECK-DAG: {{^  helper_asm$}}
; CHECK-DAG: {{^  helper_al$}}
; CHECK-DAG: {{^  helper_sec$}}
; CHECK-LABEL: Single-Threaded Functions
; CHECK: {{^  helper$}}
; CHECK-LABEL: Unclassified Functions
