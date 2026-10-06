; Shape 31: a local-linkage global that code this unit's IR does not show can
; still reach -- other units through the linker's __start_/__stop_ bounds of
; its explicit section or through an alias with external linkage, and
; assembler text naming the symbol. None of these is a use in the IR, so the
; privacy walk and the protected-global scan saw nothing and concluded
; "private" / "protected".
;
; Mutexes, each held across the opaque @ext() by one thread and around the
; store by the other: @pm is private, so @pdata stays protected (the positive
; control). @sm sits in a named section, @am has an external alias, @qm is
; named by inline asm: another unit's code can release each of them inside
; @ext(), so their data is not protected.
;
; Callbacks: @cb releases @cm and is named by inline asm ("call cb"), so an
; opaque call may run it; @cb2 releases @cm2 and nothing names it, so @c2data
; stays protected.
;
; Data: @secdata sits in a named section and @aldata has an external alias;
; both are written only under the private @pm, yet another unit can reach
; them under no lock, so neither is protected.

; The printed order is not stable, so the positives and the negatives are
; checked in separate runs.
; RUN: opt < %s -passes='print<lock-ownership>' -disable-output 2>&1 | FileCheck %s --check-prefix=POS
; RUN: opt < %s -passes='print<lock-ownership>' -disable-output 2>&1 | FileCheck %s --check-prefix=NEG

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@pm = internal global i64 0, align 8
@sm = internal global i64 0, section "app_locks", align 8
@am = internal global i64 0, align 8
@am_alias = alias i64, ptr @am
@qm = internal global i64 0, align 8
@cm = internal global i64 0, align 8
@cm2 = internal global i64 0, align 8

@pdata = internal global i32 0, align 4
@sdata = internal global i32 0, align 4
@adata = internal global i32 0, align 4
@qdata = internal global i32 0, align 4
@cdata = internal global i32 0, align 4
@c2data = internal global i32 0, align 4
@secdata = internal global i32 0, section "app_data", align 4
@aldata = internal global i32 0, align 4
@aldata_alias = alias i32, ptr @aldata

declare i32 @pthread_mutex_lock(ptr)
declare i32 @pthread_mutex_unlock(ptr)
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @ext()

define internal void @names_by_asm() {
  call void asm sideeffect "leaq qm(%rip), %rax", "~{rax},~{dirflag},~{fpsr},~{flags}"()
  call void asm sideeffect "call cb", "~{dirflag},~{fpsr},~{flags}"()
  ret void
}
define internal void @cb() {
  %u = call i32 @pthread_mutex_unlock(ptr @cm)
  ret void
}
define internal void @cb2() {
  %u = call i32 @pthread_mutex_unlock(ptr @cm2)
  ret void
}

define internal ptr @pdata_a(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @pm)
  call void @ext()
  store i32 1, ptr @pdata, align 4
  store i32 1, ptr @secdata, align 4
  store i32 1, ptr @aldata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @pm)
  ret ptr null
}
define internal ptr @pdata_b(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @pm)
  store i32 2, ptr @pdata, align 4
  store i32 2, ptr @secdata, align 4
  store i32 2, ptr @aldata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @pm)
  ret ptr null
}

define internal ptr @sdata_a(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @sm)
  call void @ext()
  store i32 1, ptr @sdata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @sm)
  ret ptr null
}
define internal ptr @sdata_b(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @sm)
  store i32 2, ptr @sdata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @sm)
  ret ptr null
}

define internal ptr @adata_a(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @am)
  call void @ext()
  store i32 1, ptr @adata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @am)
  ret ptr null
}
define internal ptr @adata_b(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @am)
  store i32 2, ptr @adata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @am)
  ret ptr null
}

define internal ptr @qdata_a(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @qm)
  call void @ext()
  store i32 1, ptr @qdata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @qm)
  ret ptr null
}
define internal ptr @qdata_b(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @qm)
  store i32 2, ptr @qdata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @qm)
  ret ptr null
}

define internal ptr @cdata_a(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @cm)
  call void @ext()
  store i32 1, ptr @cdata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @cm)
  ret ptr null
}
define internal ptr @cdata_b(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @cm)
  store i32 2, ptr @cdata, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @cm)
  ret ptr null
}

define internal ptr @c2data_a(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @cm2)
  call void @ext()
  store i32 1, ptr @c2data, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @cm2)
  ret ptr null
}
define internal ptr @c2data_b(ptr %arg) {
  %l = call i32 @pthread_mutex_lock(ptr @cm2)
  store i32 2, ptr @c2data, align 4
  %u = call i32 @pthread_mutex_unlock(ptr @cm2)
  ret ptr null
}

define i32 @main() {
  %t = alloca i64, align 8
  %c0a = call i32 @pthread_create(ptr %t, ptr null, ptr @pdata_a, ptr null)
  %c0b = call i32 @pthread_create(ptr %t, ptr null, ptr @pdata_b, ptr null)
  %c1a = call i32 @pthread_create(ptr %t, ptr null, ptr @sdata_a, ptr null)
  %c1b = call i32 @pthread_create(ptr %t, ptr null, ptr @sdata_b, ptr null)
  %c2a = call i32 @pthread_create(ptr %t, ptr null, ptr @adata_a, ptr null)
  %c2b = call i32 @pthread_create(ptr %t, ptr null, ptr @adata_b, ptr null)
  %c3a = call i32 @pthread_create(ptr %t, ptr null, ptr @qdata_a, ptr null)
  %c3b = call i32 @pthread_create(ptr %t, ptr null, ptr @qdata_b, ptr null)
  %c4a = call i32 @pthread_create(ptr %t, ptr null, ptr @cdata_a, ptr null)
  %c4b = call i32 @pthread_create(ptr %t, ptr null, ptr @cdata_b, ptr null)
  %c5a = call i32 @pthread_create(ptr %t, ptr null, ptr @c2data_a, ptr null)
  %c5b = call i32 @pthread_create(ptr %t, ptr null, ptr @c2data_b, ptr null)
  ret i32 0
}

; POS: Protected Global Variables
; POS-DAG: * pdata
; POS-DAG: * c2data

; NEG: Protected Global Variables
; NEG-NOT: * sdata
; NEG-NOT: * adata
; NEG-NOT: * qdata
; NEG-NOT: * cdata
; NEG-NOT: * secdata
; NEG-NOT: * aldata
