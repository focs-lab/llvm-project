// The content of this file is x86_64-only:
#if defined(__x86_64__)

#include "sanitizer_common/sanitizer_asm.h"

#if !defined(__APPLE__)
.section .text
#else
.section __TEXT,__text
#endif

ASM_HIDDEN(__tsan_setjmp)
#if defined(__NetBSD__)
.comm _ZN14__interception15real___setjmp14E,8,8
#elif !defined(__APPLE__)
.comm _ZN14__interception11real_setjmpE,8,8
#endif
#if defined(__NetBSD__)
.globl ASM_SYMBOL_INTERCEPTOR(__setjmp14)
ASM_TYPE_FUNCTION(ASM_SYMBOL_INTERCEPTOR(__setjmp14))
ASM_SYMBOL_INTERCEPTOR(__setjmp14):
#else
.globl ASM_SYMBOL_INTERCEPTOR(setjmp)
ASM_TYPE_FUNCTION(ASM_SYMBOL_INTERCEPTOR(setjmp))
ASM_SYMBOL_INTERCEPTOR(setjmp):
#endif
  CFI_STARTPROC
  _CET_ENDBR
  // save env parameter
  push %rdi
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%rdi, 0)
  // obtain SP, store in %rdi, first argument to `void __tsan_setjmp(uptr sp)`
#if defined(__FreeBSD__) || defined(__NetBSD__)
  lea 8(%rsp), %rdi
#elif defined(__linux__) || defined(__APPLE__)
  lea 16(%rsp), %rdi
#else
# error "Unknown platform"
#endif
  // call tsan interceptor
  call ASM_SYMBOL(__tsan_setjmp)
  // restore env parameter
  pop %rdi
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rdi)
  // tail jump to libc setjmp
  movl $0, %eax
#if defined(__NetBSD__)
  movq _ZN14__interception15real___setjmp14E@GOTPCREL(%rip), %rdx
  jmp *(%rdx)
#elif !defined(__APPLE__)
  movq _ZN14__interception11real_setjmpE@GOTPCREL(%rip), %rdx
  jmp *(%rdx)
#else
  jmp ASM_SYMBOL(setjmp)
#endif
  CFI_ENDPROC
#if defined(__NetBSD__)
ASM_SIZE(ASM_SYMBOL_INTERCEPTOR(__setjmp14))
#else
ASM_SIZE(ASM_SYMBOL_INTERCEPTOR(setjmp))
#endif

.comm _ZN14__interception12real__setjmpE,8,8
.globl ASM_SYMBOL_INTERCEPTOR(_setjmp)
ASM_TYPE_FUNCTION(ASM_SYMBOL_INTERCEPTOR(_setjmp))
ASM_SYMBOL_INTERCEPTOR(_setjmp):
  CFI_STARTPROC
  _CET_ENDBR
  // save env parameter
  push %rdi
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%rdi, 0)
  // obtain SP, store in %rdi, first argument to `void __tsan_setjmp(uptr sp)`
#if defined(__FreeBSD__) || defined(__NetBSD__)
  lea 8(%rsp), %rdi
#elif defined(__linux__) || defined(__APPLE__)
  lea 16(%rsp), %rdi
#else
# error "Unknown platform"
#endif
  // call tsan interceptor
  call ASM_SYMBOL(__tsan_setjmp)
  // restore env parameter
  pop %rdi
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rdi)
  // tail jump to libc setjmp
  movl $0, %eax
#if !defined(__APPLE__)
  movq _ZN14__interception12real__setjmpE@GOTPCREL(%rip), %rdx
  jmp *(%rdx)
#else
  jmp ASM_SYMBOL(_setjmp)
#endif
  CFI_ENDPROC
ASM_SIZE(ASM_SYMBOL_INTERCEPTOR(_setjmp))

#if defined(__NetBSD__)
.comm _ZN14__interception18real___sigsetjmp14E,8,8
.globl ASM_SYMBOL_INTERCEPTOR(__sigsetjmp14)
ASM_TYPE_FUNCTION(ASM_SYMBOL_INTERCEPTOR(__sigsetjmp14))
ASM_SYMBOL_INTERCEPTOR(__sigsetjmp14):
#else
.comm _ZN14__interception14real_sigsetjmpE,8,8
.globl ASM_SYMBOL_INTERCEPTOR(sigsetjmp)
ASM_TYPE_FUNCTION(ASM_SYMBOL_INTERCEPTOR(sigsetjmp))
ASM_SYMBOL_INTERCEPTOR(sigsetjmp):
#endif
  CFI_STARTPROC
  _CET_ENDBR
  // save env parameter
  push %rdi
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%rdi, 0)
  // save savesigs parameter
  push %rsi
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%rsi, 0)
  // align stack frame
  sub $8, %rsp
  CFI_ADJUST_CFA_OFFSET(8)
  // obtain SP, store in %rdi, first argument to `void __tsan_setjmp(uptr sp)`
#if defined(__FreeBSD__) || defined(__NetBSD__)
  lea 24(%rsp), %rdi
#elif defined(__linux__) || defined(__APPLE__)
  lea 32(%rsp), %rdi
#else
# error "Unknown platform"
#endif
  // call tsan interceptor
  call ASM_SYMBOL(__tsan_setjmp)
  // unalign stack frame
  add $8, %rsp
  CFI_ADJUST_CFA_OFFSET(-8)
  // restore savesigs parameter
  pop %rsi
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rsi)
  // restore env parameter
  pop %rdi
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rdi)
  // tail jump to libc sigsetjmp
  movl $0, %eax
#if defined(__NetBSD__)
  movq _ZN14__interception18real___sigsetjmp14E@GOTPCREL(%rip), %rdx
  jmp *(%rdx)
#elif !defined(__APPLE__)
  movq _ZN14__interception14real_sigsetjmpE@GOTPCREL(%rip), %rdx
  jmp *(%rdx)
#else
  jmp ASM_SYMBOL(sigsetjmp)
#endif
  CFI_ENDPROC
#if defined(__NetBSD__)
ASM_SIZE(ASM_SYMBOL_INTERCEPTOR(__sigsetjmp14))
#else
ASM_SIZE(ASM_SYMBOL_INTERCEPTOR(sigsetjmp))
#endif

#if !defined(__APPLE__) && !defined(__NetBSD__)
.comm _ZN14__interception16real___sigsetjmpE,8,8
.globl ASM_SYMBOL_INTERCEPTOR(__sigsetjmp)
ASM_TYPE_FUNCTION(ASM_SYMBOL_INTERCEPTOR(__sigsetjmp))
ASM_SYMBOL_INTERCEPTOR(__sigsetjmp):
  CFI_STARTPROC
  _CET_ENDBR
  // save env parameter
  push %rdi
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%rdi, 0)
  // save savesigs parameter
  push %rsi
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%rsi, 0)
  // align stack frame
  sub $8, %rsp
  CFI_ADJUST_CFA_OFFSET(8)
  // obtain SP, store in %rdi, first argument to `void __tsan_setjmp(uptr sp)`
#if defined(__FreeBSD__)
  lea 24(%rsp), %rdi
#else
  lea 32(%rsp), %rdi
#endif
  // call tsan interceptor
  call ASM_SYMBOL(__tsan_setjmp)
  // unalign stack frame
  add $8, %rsp
  CFI_ADJUST_CFA_OFFSET(-8)
  // restore savesigs parameter
  pop %rsi
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rsi)
  // restore env parameter
  pop %rdi
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rdi)
  // tail jump to libc sigsetjmp
  movl $0, %eax
  movq _ZN14__interception16real___sigsetjmpE@GOTPCREL(%rip), %rdx
  jmp *(%rdx)
  CFI_ENDPROC
ASM_SIZE(ASM_SYMBOL_INTERCEPTOR(__sigsetjmp))
#endif  // !defined(__APPLE__) && !defined(__NetBSD__)

#if defined(__linux__)
// preserve_most access entries of sizes 1-8 (-tsan-preserve-most-entries): the
// caller keeps every general-purpose register but R11 across the call. The hit
// test (ContainsSameAccess) runs here in R11, one saved register (RAX) and XMM
// registers, which the convention leaves to the caller. A miss saves the
// registers the C convention may clobber and calls __tsan_pm_miss_* with the
// shadow cell and access word it computed and the return address as the pc, as
// the plain entries pass it; that continues exactly where MemoryAccess does
// after its own test. The constants are checked at start-up (CheckInlineHitTestAbi, which checks the same
// constants for the inline hit test).
.section .rodata
.p2align 4
.Ltsan_pm_ro:
  .long 0x40000000, 0x40000000, 0x40000000, 0x40000000
.Ltsan_pm_shadow_add:
  .quad 0x100000000000
// ((1 << size) - 1) << (addr & 7), truncated to the cell's 8 bytes
.Ltsan_pm_mask1:
  .byte 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80
.Ltsan_pm_mask2:
  .byte 0x03, 0x06, 0x0c, 0x18, 0x30, 0x60, 0xc0, 0x80
.Ltsan_pm_mask4:
  .byte 0x0f, 0x1e, 0x3c, 0x78, 0xf0, 0xe0, 0xc0, 0x80
.section .text

.macro TSAN_PM_ENTRY name, size, isread, slow
.globl \name
.type \name, @function
.p2align 4
\name:
  CFI_STARTPROC
  _CET_ENDBR
  push %rax
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%rax, 0)
.if \size == 8
  movl $0xff, %eax
.else
  lea .Ltsan_pm_mask\size(%rip), %r11
  movl %edi, %eax
  andl $7, %eax
  movzbl (%r11,%rax), %eax
.endif
  // the thread: `current` at byte 40 of the TLS placeholder; its fast state first
  movq __tsan_thread_placeholder_local@GOTTPOFF(%rip), %r11
  movq %fs:40(%r11), %r11
  orl (%r11), %eax
.if \isread
  orl $0x40000000, %eax
.endif
  movd %eax, %xmm0
  pshufd $0, %xmm0, %xmm0
  // shadow cell: 0x100000000000 + ((addr & 0xffff8ffffffffff8) << 1)
  movabsq $0xffff8ffffffffff8, %r11
  andq %rdi, %r11
  addq %r11, %r11
  addq .Ltsan_pm_shadow_add(%rip), %r11
  movdqa (%r11), %xmm1
.if \isread
  movdqa .Ltsan_pm_ro(%rip), %xmm2
  movdqa %xmm1, %xmm3
  por %xmm2, %xmm3
  pcmpeqd %xmm0, %xmm3
  pcmpeqd %xmm2, %xmm1
  por %xmm3, %xmm1
.else
  pcmpeqd %xmm0, %xmm1
.endif
  movmskps %xmm1, %eax
  testl %eax, %eax
  jz 1f
  .cfi_remember_state
  pop %rax
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rax)
  ret
1:
  .cfi_restore_state
  // RAX is saved; save the rest the C convention may clobber, and hand over
  // what the test computed: shadow cell (R11) and access word (XMM0).
  push %rcx
  CFI_ADJUST_CFA_OFFSET(8)
  push %rdx
  CFI_ADJUST_CFA_OFFSET(8)
  push %rsi
  CFI_ADJUST_CFA_OFFSET(8)
  push %rdi
  CFI_ADJUST_CFA_OFFSET(8)
  push %r8
  CFI_ADJUST_CFA_OFFSET(8)
  push %r9
  CFI_ADJUST_CFA_OFFSET(8)
  push %r10
  CFI_ADJUST_CFA_OFFSET(8)
  sub $8, %rsp
  CFI_ADJUST_CFA_OFFSET(8)
  movq %r11, %rdx
  movd %xmm0, %ecx
  movq 72(%rsp), %rsi
  call \slow
  add $8, %rsp
  CFI_ADJUST_CFA_OFFSET(-8)
  pop %r10
  CFI_ADJUST_CFA_OFFSET(-8)
  pop %r9
  CFI_ADJUST_CFA_OFFSET(-8)
  pop %r8
  CFI_ADJUST_CFA_OFFSET(-8)
  pop %rdi
  CFI_ADJUST_CFA_OFFSET(-8)
  pop %rsi
  CFI_ADJUST_CFA_OFFSET(-8)
  pop %rdx
  CFI_ADJUST_CFA_OFFSET(-8)
  pop %rcx
  CFI_ADJUST_CFA_OFFSET(-8)
  pop %rax
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rax)
  ret
  CFI_ENDPROC
.size \name, .-\name
.endm

TSAN_PM_ENTRY __tsan_read1_pm, 1, 1, __tsan_pm_miss_read1
TSAN_PM_ENTRY __tsan_read2_pm, 2, 1, __tsan_pm_miss_read2
TSAN_PM_ENTRY __tsan_read4_pm, 4, 1, __tsan_pm_miss_read4
TSAN_PM_ENTRY __tsan_read8_pm, 8, 1, __tsan_pm_miss_read8
TSAN_PM_ENTRY __tsan_write1_pm, 1, 0, __tsan_pm_miss_write1
TSAN_PM_ENTRY __tsan_write2_pm, 2, 0, __tsan_pm_miss_write2
TSAN_PM_ENTRY __tsan_write4_pm, 4, 0, __tsan_pm_miss_write4
TSAN_PM_ENTRY __tsan_write8_pm, 8, 0, __tsan_pm_miss_write8

// u32 __tsan_check_batch{2,3,4}(u64 kinds, void *a0, ..., void *a(k-1)), preserve_most:
// the fast-path hit test (ContainsSameAccess) of each member in order, returning the index of the first
// member that misses, or k when every member hits. Nothing is recorded, traced or reported: on a miss at i
// the caller runs the ordinary entries for members i..k-1, in order. A leaf: it calls nothing, and keeps every
// general-purpose register but R11 and the result in EAX; RBX and R10 are saved and restored.
//
// kinds: member j in bits [4j+3:4j]: [1:0] log2(size), [2] read, [3] zero. Members are plain accesses aligned
// to their size (the byte mask assumes it). The fast state is loaded once: nothing inside a batch can move it.
// The constants are checked at start-up (CheckBatchEntryAbi).

.section .rodata
.p2align 4
.Ltsan_batch_ro:
  .long 0x40000000, 0x40000000, 0x40000000, 0x40000000
.Ltsan_batch_shadow_add:
  .quad 0x100000000000
// ((1 << size) - 1) << (addr & 7), truncated to the cell's 8 bytes, row = log2(size)
.p2align 5
.globl __tsan_batch_mask_table
.hidden __tsan_batch_mask_table
__tsan_batch_mask_table:
.Ltsan_batch_mask:
  .byte 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80
  .byte 0x03, 0x06, 0x0c, 0x18, 0x30, 0x60, 0xc0, 0x80
  .byte 0x0f, 0x1e, 0x3c, 0x78, 0xf0, 0xe0, 0xc0, 0x80
  .byte 0xff, 0xfe, 0xfc, 0xf8, 0xf0, 0xe0, 0xc0, 0x80
.section .text

// One member: address in \areg, its kind in the low 4 bits of RBX, the fast state in R10D.
// Branches to \miss when the member misses; otherwise shifts RBX to the next member.
.macro TSAN_BATCH_MEMBER areg, miss
  // eax = mask[log2size][addr & 7]
  movl %ebx, %eax
  andl $3, %eax
  shll $3, %eax
  movq \areg, %r11
  andl $7, %r11d
  addl %r11d, %eax
  leaq .Ltsan_batch_mask(%rip), %r11
  movzbl (%r11,%rax), %eax
  // cur = fast state | mask | read bit (kind bit 2 -> shadow bit 30)
  orl %r10d, %eax
  movl %ebx, %r11d
  andl $4, %r11d
  shll $28, %r11d
  orl %r11d, %eax
  movd %r11d, %xmm1
  pshufd $0, %xmm1, %xmm1           // or-mask: the read bit for a read, 0 for a write
  testl %r11d, %r11d
  cmovzl %eax, %r11d                // second compare: the read-only marker for a read, cur for a write
  movd %eax, %xmm0
  pshufd $0, %xmm0, %xmm0
  movd %r11d, %xmm2
  pshufd $0, %xmm2, %xmm2
  // shadow cell: 0x100000000000 + ((addr & 0xffff8ffffffffff8) << 1)
  movabsq $0xffff8ffffffffff8, %r11
  andq \areg, %r11
  addq %r11, %r11
  addq .Ltsan_batch_shadow_add(%rip), %r11
  movdqa (%r11), %xmm3
  movdqa %xmm3, %xmm4
  por %xmm1, %xmm4
  pcmpeqd %xmm0, %xmm4              // (s | or-mask) == cur: the same access (a read also matches a write)
  pcmpeqd %xmm2, %xmm3              // s == read-only marker (reads)
  por %xmm4, %xmm3
  movmskps %xmm3, %eax
  testl %eax, %eax
  jz \miss
  shrq $4, %rbx
.endm

.macro TSAN_CHECK_BATCH name, k
.globl \name
.type \name, @function
.p2align 4
\name:
  CFI_STARTPROC
  _CET_ENDBR
  push %rbx
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%rbx, 0)
  push %r10
  CFI_ADJUST_CFA_OFFSET(8)
  CFI_REL_OFFSET(%r10, 0)
  movq __tsan_thread_placeholder_local@GOTTPOFF(%rip), %r11
  movq %fs:40(%r11), %r11
  movl (%r11), %r10d
  movq %rdi, %rbx
  TSAN_BATCH_MEMBER %rsi, 10f
  TSAN_BATCH_MEMBER %rdx, 11f
.if \k >= 3
  TSAN_BATCH_MEMBER %rcx, 12f
.endif
.if \k >= 4
  TSAN_BATCH_MEMBER %r8, 13f
.endif
  movl $\k, %eax
  jmp 20f
10:
  xorl %eax, %eax
  jmp 20f
11:
  movl $1, %eax
.if \k >= 3
  jmp 20f
12:
  movl $2, %eax
.endif
.if \k >= 4
  jmp 20f
13:
  movl $3, %eax
.endif
20:
  pop %r10
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%r10)
  pop %rbx
  CFI_ADJUST_CFA_OFFSET(-8)
  CFI_RESTORE(%rbx)
  ret
  CFI_ENDPROC
.size \name, .-\name
.endm

TSAN_CHECK_BATCH __tsan_check_batch2, 2
TSAN_CHECK_BATCH __tsan_check_batch3, 3
TSAN_CHECK_BATCH __tsan_check_batch4, 4

// Signature-specialised batch entries: to follow batch-entries.S inside its `#if defined(__linux__)`
// (it uses that block's .Ltsan_batch_mask, .Ltsan_batch_ro and .Ltsan_batch_shadow_add).
//
// u32 __tsan_check_batch_<sig>(void *a0, ..., void *a(k-1)), preserve_most: the same contract as
// __tsan_check_batch<k> for one fixed signature (members' kinds and sizes in order, e.g. r8w8), so it takes
// no kinds argument: addresses in RDI, RSI, RDX, RCX. A leaf that touches only RAX (the result), R11 and
// XMM registers: the fast state is kept in XMM6 for the batch, and the read-only marker in XMM5.

// One member of a fixed kind: address in \areg, read \rd (0/1), log2(size) \lg.
.macro TSAN_BATCH_SPEC_MEMBER areg, rd, lg, miss
.if \lg == 3
  movd %xmm6, %eax
  orl $0xff, %eax                   // an aligned 8-byte access covers the whole cell
.else
  movq \areg, %r11
  andl $7, %r11d
  leaq .Ltsan_batch_mask+8*\lg(%rip), %rax
  movzbl (%rax,%r11), %eax
  movd %xmm6, %r11d
  orl %r11d, %eax
.endif
.if \rd
  orl $0x40000000, %eax
.endif
  movd %eax, %xmm0
  pshufd $0, %xmm0, %xmm0
  movabsq $0xffff8ffffffffff8, %r11
  andq \areg, %r11
  addq %r11, %r11
  addq .Ltsan_batch_shadow_add(%rip), %r11
  movdqa (%r11), %xmm1
.if \rd
  movdqa %xmm1, %xmm2
  por %xmm5, %xmm2
  pcmpeqd %xmm0, %xmm2              // (s | read bit) == cur: the same read, or a write
  pcmpeqd %xmm5, %xmm1              // s == read-only marker
  por %xmm2, %xmm1
.else
  pcmpeqd %xmm0, %xmm1              // s == cur
.endif
  movmskps %xmm1, %eax
  testl %eax, %eax
  jz \miss
.endm

// TSAN_CHECK_BATCH_SPEC name, k, rd0, lg0, rd1, lg1[, rd2, lg2[, rd3, lg3]]
.macro TSAN_CHECK_BATCH_SPEC name, k, rd0, lg0, rd1, lg1, rd2=0, lg2=0, rd3=0, lg3=0
.globl \name
.type \name, @function
.p2align 4
\name:
  CFI_STARTPROC
  _CET_ENDBR
  movq __tsan_thread_placeholder_local@GOTTPOFF(%rip), %r11
  movq %fs:40(%r11), %r11
  movd (%r11), %xmm6
.if \rd0 + \rd1 + \rd2 + \rd3
  movdqa .Ltsan_batch_ro(%rip), %xmm5
.endif
  TSAN_BATCH_SPEC_MEMBER %rdi, \rd0, \lg0, 10f
  TSAN_BATCH_SPEC_MEMBER %rsi, \rd1, \lg1, 11f
.if \k >= 3
  TSAN_BATCH_SPEC_MEMBER %rdx, \rd2, \lg2, 12f
.endif
.if \k >= 4
  TSAN_BATCH_SPEC_MEMBER %rcx, \rd3, \lg3, 13f
.endif
  movl $\k, %eax
  ret
10:
  xorl %eax, %eax
  ret
11:
  movl $1, %eax
  ret
.if \k >= 3
12:
  movl $2, %eax
  ret
.endif
.if \k >= 4
13:
  movl $3, %eax
  ret
.endif
  CFI_ENDPROC
.size \name, .-\name
.endm

// The signatures: the most frequent in SQLite, memcached and FFmpeg (each one's top 12 by executed checks,
// stock and AllOpt+peel), from the step-2 site counts.
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r1r1, 2, 1, 0, 1, 0
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r1r2, 2, 1, 0, 1, 1
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r1r4, 2, 1, 0, 1, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r4r2, 2, 1, 2, 1, 1
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r4r4, 2, 1, 2, 1, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8r2, 2, 1, 3, 1, 1
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8r4, 2, 1, 3, 1, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8r8, 2, 1, 3, 1, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8w8, 2, 1, 3, 0, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w4r8, 2, 0, 2, 1, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w4w4, 2, 0, 2, 0, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w4w8, 2, 0, 2, 0, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w8r4, 2, 0, 3, 1, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w8r8, 2, 0, 3, 1, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r1r1r1, 3, 1, 0, 1, 0, 1, 0
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r4r4r4, 3, 1, 2, 1, 2, 1, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r4r8w4, 3, 1, 2, 1, 3, 0, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8w8w8, 3, 1, 3, 0, 3, 0, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w2w4r8, 3, 0, 1, 0, 2, 1, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w4w4r4, 3, 0, 2, 0, 2, 1, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r1r1r1r1, 4, 1, 0, 1, 0, 1, 0, 1, 0
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r1r1w4r1, 4, 1, 0, 1, 0, 0, 2, 1, 0
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r2w2r2w2, 4, 1, 1, 0, 1, 1, 1, 0, 1
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r4r4r4r4, 4, 1, 2, 1, 2, 1, 2, 1, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8r1r1r1, 4, 1, 3, 1, 0, 1, 0, 1, 0
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8r2r8r1, 4, 1, 3, 1, 1, 1, 3, 1, 0
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8r4r4r4, 4, 1, 3, 1, 2, 1, 2, 1, 2
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8r4r8r8, 4, 1, 3, 1, 2, 1, 3, 1, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_r8w1w1r8, 4, 1, 3, 0, 0, 0, 0, 1, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w1r8r2r8, 4, 0, 0, 1, 3, 1, 1, 1, 3
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w2w8w1w1, 4, 0, 1, 0, 3, 0, 0, 0, 0
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w8w4w8r2, 4, 0, 3, 0, 2, 0, 3, 1, 1
TSAN_CHECK_BATCH_SPEC __tsan_check_batch_w8w8w1w4, 4, 0, 3, 0, 3, 0, 0, 0, 2
#endif  // defined(__linux__)

NO_EXEC_STACK_DIRECTIVE

#endif
