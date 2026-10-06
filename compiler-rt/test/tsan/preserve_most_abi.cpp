// The preserve_most access entries (-tsan-preserve-most-entries) keep every
// general-purpose register but R11, whatever path a check takes: a miss that
// records the access, a hit, a read of read-only data, an ignored thread, and a
// race report. Each entry is called from assembly with a distinct value in
// every other register, RDI holding the address, and must return them all
// unchanged. The racing write comes from an explicit call of the plain entry,
// so no analysis flag can remove it.
//
// RUN: %clangxx_tsan -O1 %s -o %t
// RUN: %env_tsan_opts=suppress_equal_stacks=0:suppress_equal_addresses=0 not %run %t 2>&1 | FileCheck %s
// UNSUPPORTED: !x86_64-target-arch, darwin
#include "test.h"
#include <stdint.h>

extern "C" {
// Calls fn(addr) with every other register but RSP and R11 set to
// 0x5a00000000000000 + its index in out[] (see kReg), and stores each register
// after the call into out[], RDI last.
void pm_probe(void (*fn)(void *), void *addr, uint64_t out[14]);
void __tsan_write1(void *addr);
void __tsan_ignore_thread_begin();
void __tsan_ignore_thread_end();
#define PM(name) void name(void *);
PM(__tsan_read1_pm) PM(__tsan_read2_pm) PM(__tsan_read4_pm)
PM(__tsan_read8_pm) PM(__tsan_read16_pm) PM(__tsan_write1_pm)
PM(__tsan_write2_pm) PM(__tsan_write4_pm) PM(__tsan_write8_pm)
PM(__tsan_write16_pm) PM(__tsan_unaligned_read2_pm)
PM(__tsan_unaligned_read4_pm) PM(__tsan_unaligned_read8_pm)
PM(__tsan_unaligned_read16_pm) PM(__tsan_unaligned_write2_pm)
PM(__tsan_unaligned_write4_pm) PM(__tsan_unaligned_write8_pm)
PM(__tsan_unaligned_write16_pm)
}

asm(R"(
  .pushsection .text
  .p2align 4
  .globl pm_probe
  .type pm_probe, @function
pm_probe:
  push %rbp
  push %rbx
  push %r12
  push %r13
  push %r14
  push %r15
  push %rdx
  push %rdi
  sub $8, %rsp
  mov %rsi, %rdi
  movabs $0x5a00000000000000, %rax
  movabs $0x5a00000000000001, %rbx
  movabs $0x5a00000000000002, %rcx
  movabs $0x5a00000000000003, %rdx
  movabs $0x5a00000000000004, %rsi
  movabs $0x5a00000000000005, %rbp
  movabs $0x5a00000000000006, %r8
  movabs $0x5a00000000000007, %r9
  movabs $0x5a00000000000008, %r10
  movabs $0x5a00000000000009, %r12
  movabs $0x5a0000000000000a, %r13
  movabs $0x5a0000000000000b, %r14
  movabs $0x5a0000000000000c, %r15
  mov 8(%rsp), %r11
  call *%r11
  mov 16(%rsp), %r11
  mov %rax, 0(%r11)
  mov %rbx, 8(%r11)
  mov %rcx, 16(%r11)
  mov %rdx, 24(%r11)
  mov %rsi, 32(%r11)
  mov %rbp, 40(%r11)
  mov %r8, 48(%r11)
  mov %r9, 56(%r11)
  mov %r10, 64(%r11)
  mov %r12, 72(%r11)
  mov %r13, 80(%r11)
  mov %r14, 88(%r11)
  mov %r15, 96(%r11)
  mov %rdi, 104(%r11)
  add $24, %rsp
  pop %r15
  pop %r14
  pop %r13
  pop %r12
  pop %rbx
  pop %rbp
  ret
  .size pm_probe, .-pm_probe
  .popsection
)");

static const char *const kReg[14] = {"rax", "rbx", "rcx", "rdx", "rsi",
                                     "rbp", "r8",  "r9",  "r10", "r12",
                                     "r13", "r14", "r15", "rdi"};

struct Entry {
  const char *name;
  void (*fn)(void *);
  unsigned size;
  bool read, unaligned;
};

#define E(n, size, read, unaligned) {#n, n, size, read, unaligned}
static const Entry kEntries[] = {
    E(__tsan_read1_pm, 1, true, false),
    E(__tsan_read2_pm, 2, true, false),
    E(__tsan_read4_pm, 4, true, false),
    E(__tsan_read8_pm, 8, true, false),
    E(__tsan_read16_pm, 16, true, false),
    E(__tsan_write1_pm, 1, false, false),
    E(__tsan_write2_pm, 2, false, false),
    E(__tsan_write4_pm, 4, false, false),
    E(__tsan_write8_pm, 8, false, false),
    E(__tsan_write16_pm, 16, false, false),
    E(__tsan_unaligned_read2_pm, 2, true, true),
    E(__tsan_unaligned_read4_pm, 4, true, true),
    E(__tsan_unaligned_read8_pm, 8, true, true),
    E(__tsan_unaligned_read16_pm, 16, true, true),
    E(__tsan_unaligned_write2_pm, 2, false, true),
    E(__tsan_unaligned_write4_pm, 4, false, true),
    E(__tsan_unaligned_write8_pm, 8, false, true),
    E(__tsan_unaligned_write16_pm, 16, false, true),
};
const int kN = sizeof(kEntries) / sizeof(kEntries[0]);

// One 64-byte row per entry and phase, so no two share a shadow cell.
enum { kFirst, kIgnored, kRace, kPhases };
alignas(64) static char Buf[kN][kPhases][64];
alignas(64) static const char RO[64] = {1, 2, 3, 4, 5, 6, 7, 8, 9};

// Where an entry's access starts in its row: aligned for the plain entries,
// at a nonzero offset within the granule where the size allows (the byte mask
// then comes from further into the table); unaligned, crossing into the next
// granule from 8 bytes, for the unaligned ones.
static unsigned Offset(const Entry &e) {
  if (e.unaligned)
    return 3;
  switch (e.size) {
  case 1: return 5;
  case 2: return 6;
  case 4: return 4;
  default: return 0;
  }
}

static int Bad;

static void Probe(const Entry &e, const char *path, const void *addr) {
  uint64_t out[14];
  pm_probe(e.fn, const_cast<void *>(addr), out);
  for (int k = 0; k < 14; k++) {
    uint64_t want = k == 13 ? (uint64_t)addr : 0x5a00000000000000ull + k;
    if (out[k] != want) {
      fprintf(stderr, "%s, %s: %s = 0x%llx, want 0x%llx\n", e.name, path,
              kReg[k], (unsigned long long)out[k], (unsigned long long)want);
      Bad++;
    }
  }
}

static void *Writer(void *) {
  for (int i = 0; i < kN; i++)
    __tsan_write1(&Buf[i][kRace][Offset(kEntries[i])]);
  barrier_wait(&barrier);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  for (int i = 0; i < kN; i++) {
    const Entry &e = kEntries[i];
    const char *a = &Buf[i][kFirst][Offset(e)];
    Probe(e, "miss", a);
    Probe(e, "hit", a);
    if (e.read)
      Probe(e, "read-only data", &RO[Offset(e)]);
  }
  __tsan_ignore_thread_begin();
  for (int i = 0; i < kN; i++)
    Probe(kEntries[i], "ignored", &Buf[i][kIgnored][Offset(kEntries[i])]);
  __tsan_ignore_thread_end();
  // The writer's accesses are not ordered before these: the barrier is
  // invisible to the runtime, so each probe reports a race.
  barrier_wait(&barrier);
  for (int i = 0; i < kN; i++)
    Probe(kEntries[i], "race", &Buf[i][kRace][Offset(kEntries[i])]);
  pthread_join(t, 0);
  fprintf(stderr, "registers changed: %d\n", Bad);
  return 0;
}

// CHECK-NOT: want 0x
// CHECK: registers changed: 0
// CHECK: ThreadSanitizer: reported 18 warnings
