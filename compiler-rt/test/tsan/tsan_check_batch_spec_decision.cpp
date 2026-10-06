// The signature-specialised batch entries __tsan_check_batch_<sig> take no
// kinds argument: each one's members are fixed (e.g. r8w8: an 8-byte read,
// then an 8-byte write). Each must return what the generic entry returns, the
// first member whose fast-path test (ContainsSameAccess) misses, or k, over
// random addresses (members sharing granules), fast states and shadow cells;
// it must write no cell and return every general-purpose register but R11
// unchanged, its arguments included (the result is in EAX). The entries are
// assembled from the runtime's source into a plain program, as in
// tsan_check_batch_decision.cpp.
//
// RUN: %clangxx_tsan_stock -fno-sanitize=thread -O1 -msse4.2 -std=c++17 -I%S/../../lib -I%S/../../lib/tsan/rtl %s %S/../../lib/tsan/rtl/tsan_rtl_amd64.S -o %t
// RUN: %run %t 100000 2>&1 | FileCheck %s
// UNSUPPORTED: !x86_64-target-arch, darwin
#include <emmintrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "tsan_platform.h"
#include "tsan_shadow.h"

using namespace __tsan;

extern "C" {
__attribute__((tls_model("initial-exec"), aligned(64))) __thread char
    __tsan_thread_placeholder_local[128];
}
namespace __tsan {
void build_consistency_debug() {}
void build_consistency_release() {}
} // namespace __tsan
namespace __sanitizer {
void NORETURN CheckFailed(const char *file, int line, const char *cond, u64 v1,
                          u64 v2) {
  fprintf(stderr, "CHECK failed: %s:%d %s\n", file, line, cond);
  abort();
}
} // namespace __sanitizer

// The per-access entries' miss functions and the setjmp interceptors'
// target: referenced by the same file, never called here.
#define UNUSED_ENTRY(name)                                                     \
  extern "C" void name() { abort(); }
UNUSED_ENTRY(__tsan_pm_miss_read1)
UNUSED_ENTRY(__tsan_pm_miss_read2)
UNUSED_ENTRY(__tsan_pm_miss_read4)
UNUSED_ENTRY(__tsan_pm_miss_read8)
UNUSED_ENTRY(__tsan_pm_miss_write1)
UNUSED_ENTRY(__tsan_pm_miss_write2)
UNUSED_ENTRY(__tsan_pm_miss_write4)
UNUSED_ENTRY(__tsan_pm_miss_write8)
UNUSED_ENTRY(__tsan_setjmp)

extern "C" {
void __tsan_check_batch_r1r1();
void __tsan_check_batch_r1r2();
void __tsan_check_batch_r1r4();
void __tsan_check_batch_r4r2();
void __tsan_check_batch_r4r4();
void __tsan_check_batch_r8r2();
void __tsan_check_batch_r8r4();
void __tsan_check_batch_r8r8();
void __tsan_check_batch_r8w8();
void __tsan_check_batch_w4r8();
void __tsan_check_batch_w4w4();
void __tsan_check_batch_w4w8();
void __tsan_check_batch_w8r4();
void __tsan_check_batch_w8r8();
void __tsan_check_batch_r1r1r1();
void __tsan_check_batch_r4r4r4();
void __tsan_check_batch_r4r8w4();
void __tsan_check_batch_r8w8w8();
void __tsan_check_batch_w2w4r8();
void __tsan_check_batch_w4w4r4();
void __tsan_check_batch_r1r1r1r1();
void __tsan_check_batch_r1r1w4r1();
void __tsan_check_batch_r2w2r2w2();
void __tsan_check_batch_r4r4r4r4();
void __tsan_check_batch_r8r1r1r1();
void __tsan_check_batch_r8r2r8r1();
void __tsan_check_batch_r8r4r4r4();
void __tsan_check_batch_r8r4r8r8();
void __tsan_check_batch_r8w1w1r8();
void __tsan_check_batch_w1r8r2r8();
void __tsan_check_batch_w2w8w1w1();
void __tsan_check_batch_w8w4w8r2();
void __tsan_check_batch_w8w8w1w4();
// Calls fn with RDI..R8 = args[0..4] and a distinct value in every other
// register but RSP and R11, and stores every register after the call into
// out[] in the order of kReg.
void batch_probe(void (*fn)(), const u64 args[5], u64 out[14]);
}

asm(R"(
  .pushsection .text
  .p2align 4
  .globl batch_probe
  .type batch_probe, @function
batch_probe:
  push %rbp
  push %rbx
  push %r12
  push %r13
  push %r14
  push %r15
  push %rdx
  push %rdi
  sub $8, %rsp
  mov %rsi, %r11
  mov 0(%r11), %rdi
  mov 8(%r11), %rsi
  mov 16(%r11), %rdx
  mov 24(%r11), %rcx
  mov 32(%r11), %r8
  movabs $0x5a00000000000001, %rbx
  movabs $0x5a00000000000005, %rbp
  movabs $0x5a00000000000007, %r9
  movabs $0x5a00000000000008, %r10
  movabs $0x5a00000000000009, %r12
  movabs $0x5a0000000000000a, %r13
  movabs $0x5a0000000000000b, %r14
  movabs $0x5a0000000000000c, %r15
  movabs $0x5a00000000000000, %rax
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
  .size batch_probe, .-batch_probe
  .popsection
)");

struct Spec {
  const char *name;
  void (*fn)();
  const char *sig;
};
static const Spec kSpecs[] = {
    {"__tsan_check_batch_r1r1", __tsan_check_batch_r1r1, "r1r1"},
    {"__tsan_check_batch_r1r2", __tsan_check_batch_r1r2, "r1r2"},
    {"__tsan_check_batch_r1r4", __tsan_check_batch_r1r4, "r1r4"},
    {"__tsan_check_batch_r4r2", __tsan_check_batch_r4r2, "r4r2"},
    {"__tsan_check_batch_r4r4", __tsan_check_batch_r4r4, "r4r4"},
    {"__tsan_check_batch_r8r2", __tsan_check_batch_r8r2, "r8r2"},
    {"__tsan_check_batch_r8r4", __tsan_check_batch_r8r4, "r8r4"},
    {"__tsan_check_batch_r8r8", __tsan_check_batch_r8r8, "r8r8"},
    {"__tsan_check_batch_r8w8", __tsan_check_batch_r8w8, "r8w8"},
    {"__tsan_check_batch_w4r8", __tsan_check_batch_w4r8, "w4r8"},
    {"__tsan_check_batch_w4w4", __tsan_check_batch_w4w4, "w4w4"},
    {"__tsan_check_batch_w4w8", __tsan_check_batch_w4w8, "w4w8"},
    {"__tsan_check_batch_w8r4", __tsan_check_batch_w8r4, "w8r4"},
    {"__tsan_check_batch_w8r8", __tsan_check_batch_w8r8, "w8r8"},
    {"__tsan_check_batch_r1r1r1", __tsan_check_batch_r1r1r1, "r1r1r1"},
    {"__tsan_check_batch_r4r4r4", __tsan_check_batch_r4r4r4, "r4r4r4"},
    {"__tsan_check_batch_r4r8w4", __tsan_check_batch_r4r8w4, "r4r8w4"},
    {"__tsan_check_batch_r8w8w8", __tsan_check_batch_r8w8w8, "r8w8w8"},
    {"__tsan_check_batch_w2w4r8", __tsan_check_batch_w2w4r8, "w2w4r8"},
    {"__tsan_check_batch_w4w4r4", __tsan_check_batch_w4w4r4, "w4w4r4"},
    {"__tsan_check_batch_r1r1r1r1", __tsan_check_batch_r1r1r1r1, "r1r1r1r1"},
    {"__tsan_check_batch_r1r1w4r1", __tsan_check_batch_r1r1w4r1, "r1r1w4r1"},
    {"__tsan_check_batch_r2w2r2w2", __tsan_check_batch_r2w2r2w2, "r2w2r2w2"},
    {"__tsan_check_batch_r4r4r4r4", __tsan_check_batch_r4r4r4r4, "r4r4r4r4"},
    {"__tsan_check_batch_r8r1r1r1", __tsan_check_batch_r8r1r1r1, "r8r1r1r1"},
    {"__tsan_check_batch_r8r2r8r1", __tsan_check_batch_r8r2r8r1, "r8r2r8r1"},
    {"__tsan_check_batch_r8r4r4r4", __tsan_check_batch_r8r4r4r4, "r8r4r4r4"},
    {"__tsan_check_batch_r8r4r8r8", __tsan_check_batch_r8r4r8r8, "r8r4r8r8"},
    {"__tsan_check_batch_r8w1w1r8", __tsan_check_batch_r8w1w1r8, "r8w1w1r8"},
    {"__tsan_check_batch_w1r8r2r8", __tsan_check_batch_w1r8r2r8, "w1r8r2r8"},
    {"__tsan_check_batch_w2w8w1w1", __tsan_check_batch_w2w8w1w1, "w2w8w1w1"},
    {"__tsan_check_batch_w8w4w8r2", __tsan_check_batch_w8w4w8r2, "w8w4w8r2"},
    {"__tsan_check_batch_w8w8w1w4", __tsan_check_batch_w8w8w1w4, "w8w8w1w4"},
};
static const int kNumSpecs = sizeof(kSpecs) / sizeof(kSpecs[0]);

static const char *const kReg[14] = {"rax", "rbx", "rcx", "rdx", "rsi",
                                     "rbp", "r8",  "r9",  "r10", "r12",
                                     "r13", "r14", "r15", "rdi"};

// ContainsSameAccess from tsan_rtl_access.cpp for a plain access, vectorized
// and scalar builds.
static bool RefVector(RawShadow *shadow_mem, Shadow cur, AccessType typ) {
  const __m128i access = _mm_set1_epi32(static_cast<u32>(cur.raw()));
  const __m128i shadow =
      _mm_load_si128(reinterpret_cast<__m128i *>(shadow_mem));
  if (!(typ & kAccessRead)) {
    const __m128i same = _mm_cmpeq_epi32(shadow, access);
    return _mm_movemask_epi8(same);
  }
  const __m128i read_mask = _mm_set1_epi32(static_cast<u32>(Shadow::kRodata));
  const __m128i masked_shadow = _mm_or_si128(shadow, read_mask);
  __m128i same = _mm_cmpeq_epi32(masked_shadow, access);
  if (!(typ & kAccessNoRodata)) {
    const __m128i ro = _mm_cmpeq_epi32(shadow, read_mask);
    same = _mm_or_si128(ro, same);
  }
  return _mm_movemask_epi8(same);
}

static bool RefScalar(RawShadow *s, Shadow cur, AccessType typ) {
  for (uptr i = 0; i < kShadowCnt; i++) {
    auto old = LoadShadow(&s[i]);
    if (!(typ & kAccessRead)) {
      if (old == cur.raw())
        return true;
      continue;
    }
    auto masked = static_cast<RawShadow>(static_cast<u32>(old) |
                                         static_cast<u32>(Shadow::kRodata));
    if (masked == cur.raw())
      return true;
    if (!(typ & kAccessNoRodata)) {
      if (old == Shadow::kRodata)
        return true;
    }
  }
  return false;
}

static u64 State = 0x9e3779b97f4a7c15ull;
static u32 Rand() {
  State ^= State << 13;
  State ^= State >> 7;
  State ^= State << 17;
  return static_cast<u32>(State >> 16);
}
static u32 Raw(Shadow s) { return static_cast<u32>(s.raw()); }

static FastState RandomState() {
  FastState fs;
  const u32 r = Rand();
  fs.SetSid(static_cast<Sid>(r % 4 ? r % 3 : Rand() % 256));
  fs.SetEpoch(static_cast<Epoch>(r & 0x40 ? 1 + (r >> 8) % 3
                                           : Rand() % (1u << kEpochBits)));
  if (Rand() % 8 == 0)
    fs.SetIgnoreBit();
  return fs;
}

// A shadow word, often derived from the access word of a member that uses the
// cell, so that hits, near misses and the other kind are all common.
static u32 RandomWord(FastState fs, u32 cur, uptr addr) {
  switch (Rand() % 12) {
  case 0: return static_cast<u32>(Shadow::kEmpty);
  case 1: return static_cast<u32>(Shadow::kRodata);
  case 2:
  case 3: return cur;
  case 4: return cur ^ (1u << 30);
  case 5: return (cur & ~0xffu) | (Rand() & 0xff);
  case 6: return cur ^ (static_cast<u32>(1 + Rand() % 255) << 8);
  case 7: return cur ^ (1u << 31);
  case 8: return static_cast<u32>(Shadow::FreedMarker());
  case 9: {
    FastState o = fs;
    o.SetEpoch(static_cast<Epoch>(Rand() % (1u << kEpochBits)));
    return (Raw(Shadow(o, addr, 1, kAccessWrite)) & ~0x400000ffu) |
           (cur & 0x400000ffu);
  }
  case 10: {
    const u32 size = 1u << (Rand() % 4);
    return Raw(Shadow(RandomState(), (Rand() % 8) & ~(size - 1), size,
                      Rand() % 2 ? kAccessRead : kAccessWrite));
  }
  default: return Rand();
  }
}

int main(int argc, char **argv) {
  const long n = argc > 1 ? atol(argv[1]) : 1000000;
  const uptr kBase = 0x7b0000100000ull, kGranules = 4096;
  RawShadow *const shadow_base = MemToShadow(kBase);
  if (mmap(shadow_base, kGranules * kShadowCnt * kShadowSize,
           PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1,
           0) != shadow_base) {
    perror("mmap shadow");
    return 1;
  }
  char *const thr = __tsan_thread_placeholder_local;
  memcpy(thr + 40, &thr, sizeof(thr));
  // Static, so that no zeroing memset is emitted: the runtime's headers route
  // compiler-emitted memsets to its internal one, which this program lacks.
  static long by_result[5], per_entry[64];
  long wrong = 0, ref_disagree = 0, cell_changed = 0, regs_changed = 0,
       aliased = 0;
  for (long i = 0; i < n; i++) {
    const FastState fs = RandomState();
    memcpy(thr, &fs, sizeof(u32));
    const Spec &e = kSpecs[Rand() % kNumSpecs];
    per_entry[&e - kSpecs]++;
    const int k = static_cast<int>(strlen(e.sig)) / 2;
    uptr addr[4];
    Shadow cur[4];
    AccessType typ[4];
    bool alias = false;
    for (int j = 0; j < k; j++) {
      const bool rd = e.sig[2 * j] == 'r';
      const u32 size = static_cast<u32>(e.sig[2 * j + 1] - '0');
      const uptr granule = j && Rand() % 3 == 0 ? addr[Rand() % j] & ~7ull
                                                 : kBase + (Rand() % kGranules) * 8;
      for (int m = 0; m < j; m++)
        alias |= granule == (addr[m] & ~7ull);
      addr[j] = granule + ((Rand() % 8) & ~(size - 1));
      typ[j] = rd ? kAccessRead : kAccessWrite;
      cur[j] = Shadow(fs, addr[j], size, typ[j]);
    }
    aliased += alias;
    u32 saved[4][4];
    for (int j = 0; j < k; j++) {
      RawShadow *cell = MemToShadow(addr[j]);
      bool seen = false;
      for (int m = 0; m < j; m++)
        seen |= MemToShadow(addr[m]) == cell;
      if (!seen)
        for (int w = 0; w < 4; w++)
          reinterpret_cast<u32 *>(cell)[w] = RandomWord(fs, Raw(cur[j]), addr[j]);
      memcpy(saved[j], cell, sizeof(saved[j]));
    }
    int ref = k;
    for (int j = 0; j < k && ref == k; j++) {
      RawShadow *cell = MemToShadow(addr[j]);
      const bool hit = RefVector(cell, cur[j], typ[j]);
      if (hit != RefScalar(cell, cur[j], typ[j]))
        ref_disagree++;
      if (!hit)
        ref = j;
    }
    // Addresses in RDI, RSI, RDX, RCX; unused ones and R8 carry sentinels.
    const u64 args[5] = {addr[0], addr[1], k > 2 ? addr[2] : 0x5a00000000000003ull,
                         k > 3 ? addr[3] : 0x5a00000000000002ull,
                         0x5a00000000000006ull};
    u64 out[14];
    batch_probe(e.fn, args, out);
    const int got = static_cast<int>(static_cast<u32>(out[0]));
    for (int j = 0; j < k; j++)
      if (memcmp(saved[j], MemToShadow(addr[j]), sizeof(saved[j])))
        cell_changed++;
    const u64 want[14] = {0,        0x5a00000000000001ull, args[3], args[2],
                          args[1],  0x5a00000000000005ull, args[4],
                          0x5a00000000000007ull, 0x5a00000000000008ull,
                          0x5a00000000000009ull, 0x5a0000000000000aull,
                          0x5a0000000000000bull, 0x5a0000000000000cull, args[0]};
    for (int r = 1; r < 14; r++)
      if (out[r] != want[r] && regs_changed++ < 10)
        fprintf(stderr, "REGISTER %s = %#llx, want %#llx (%s)\n", kReg[r],
                (unsigned long long)out[r], (unsigned long long)want[r], e.name);
    if (got != ref && wrong++ < 10)
      fprintf(stderr, "MISMATCH %s fs=%#x: entry %d, reference %d\n", e.name,
              *reinterpret_cast<u32 *>(thr), got, ref);
    by_result[got >= 0 && got < k ? got : 4]++;
  }
  int untested = 0;
  for (int s = 0; s < kNumSpecs; s++)
    untested += per_entry[s] == 0;
  fprintf(stderr,
          "cases %ld (%ld with members sharing a granule): first miss at 0: "
          "%ld, 1: %ld, 2: %ld, 3: %ld; all hit: %ld; entries %d, untested %d\n",
          n, aliased, by_result[0], by_result[1], by_result[2], by_result[3],
          by_result[4], kNumSpecs, untested);
  fprintf(stderr, "mismatches %ld, reference variants disagree %ld, cells "
                  "written %ld, registers changed %ld\n",
          wrong, ref_disagree, cell_changed, regs_changed);
  return 0;
}

// CHECK-NOT: MISMATCH
// CHECK-NOT: REGISTER
// CHECK: cases {{[0-9]+}} ({{[1-9][0-9]*}} with members sharing a granule): first miss at 0: {{[1-9][0-9]*}}, 1: {{[1-9][0-9]*}}, 2: {{[1-9][0-9]*}}, 3: {{[1-9][0-9]*}}; all hit: {{[1-9][0-9]*}}; entries {{[0-9]+}}, untested 0
// CHECK: mismatches 0, reference variants disagree 0, cells written 0, registers changed 0
