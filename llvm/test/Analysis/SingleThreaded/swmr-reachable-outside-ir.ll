; Shape 31 for SWMR: a local global written before any thread exists and only
; read afterwards is read-only -- unless code this unit's IR does not show can
; write it: another unit through its explicit section's __start_/__stop_
; bounds or through an alias with external linkage, or assembler text naming
; it. @ro is the positive control.

; RUN: opt < %s -passes='print<single-threaded>' -disable-output 2>&1 | FileCheck %s --implicit-check-not=ro_sec --implicit-check-not=ro_al --implicit-check-not=ro_asm

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@ro = internal global i32 0, align 4
@ro_sec = internal global i32 0, section "app_data", align 4
@ro_al = internal global i32 0, align 4
@ro_al_alias = alias i32, ptr @ro_al
@ro_asm = internal global i32 0, align 4

declare i32 @pthread_create(ptr, ptr, ptr, ptr)

define internal void @names_by_asm() {
  call void asm sideeffect "incl ro_asm(%rip)", "~{dirflag},~{fpsr},~{flags}"()
  ret void
}

define internal ptr @worker(ptr %arg) nounwind {
  %a = load i32, ptr @ro, align 4
  %b = load i32, ptr @ro_sec, align 4
  %c = load i32, ptr @ro_al, align 4
  %d = load i32, ptr @ro_asm, align 4
  ret ptr null
}

define i32 @main() nounwind {
  store i32 1, ptr @ro, align 4
  store i32 1, ptr @ro_sec, align 4
  store i32 1, ptr @ro_al, align 4
  store i32 1, ptr @ro_asm, align 4
  %t = alloca i64, align 8
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @worker, ptr null)
  ret i32 0
}

; CHECK: Read-Only Globals
; CHECK: {{^  ro$}}
