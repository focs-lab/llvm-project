// The hand-written preserve_most entries (tsan_rtl_amd64.S) run the fast-path
// test themselves. A hit where the runtime's own test would miss skips a check
// and can lose a race, so this compares the two decisions over random inputs:
// the fast state (thread slot, epoch, ignore bit), the shadow cell's four
// words (empty, read-only marker, the same access, the other kind, another
// epoch, slot or byte mask, the atomic bit, the freed markers, access words of
// other threads, random words), the access size, kind and offset in the
// granule. On a miss, the shadow cell and access word the entry hands over
// must be the ones the runtime computes (MemToShadow, Shadow).
//
// The entries are assembled from the runtime's source and linked into a plain
// program that stands in for the thread placeholder and the miss functions, so
// any fast state and shadow contents can be tried without the rest of the
// runtime. The reference is the runtime's own Shadow, FastState and
// MemToShadow, and ContainsSameAccess as tsan_rtl_access.cpp defines it for
// vectorized builds (the one this runtime is built as) and scalar ones; the
// two must agree as well.
//
// RUN: %clangxx_tsan_stock -fno-sanitize=thread -O1 -msse4.2 -std=c++17 -I%S/../../lib -I%S/../../lib/tsan/rtl %s %S/../../lib/tsan/rtl/tsan_rtl_amd64.S -o %t
// RUN: %run %t 2000000 2>&1 | FileCheck %s
// UNSUPPORTED: !x86_64-target-arch, darwin
#include <emmintrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "tsan_platform.h"
#include "tsan_shadow.h"

using namespace __tsan;

// The runtime's thread placeholder: the entries read `current` at byte 40 and
// the fast state as the first word of the thread it points to.
extern "C" {
__attribute__((tls_model("initial-exec"), aligned(64))) __thread char
    __tsan_thread_placeholder_local[128];
}

static struct {
  bool called;
  void *addr, *shadow;
  u32 cur;
  int id;
} Miss;

#define MISS_STUB(name, which)                                                 \
  extern "C" void name(void *addr, void *pc, void *shadow, u32 cur) {          \
    Miss.called = true;                                                        \
    Miss.addr = addr;                                                          \
    Miss.shadow = shadow;                                                      \
    Miss.cur = cur;                                                            \
    Miss.id = which;                                                           \
  }
MISS_STUB(__tsan_pm_miss_read1, 0)
MISS_STUB(__tsan_pm_miss_read2, 1)
MISS_STUB(__tsan_pm_miss_read4, 2)
MISS_STUB(__tsan_pm_miss_read8, 3)
MISS_STUB(__tsan_pm_miss_write1, 4)
MISS_STUB(__tsan_pm_miss_write2, 5)
MISS_STUB(__tsan_pm_miss_write4, 6)
MISS_STUB(__tsan_pm_miss_write8, 7)
// Referenced by the file's setjmp interceptors, which this program never calls,
// and by the runtime's headers.
extern "C" void __tsan_setjmp() { abort(); }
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

extern "C" {
__attribute__((preserve_most)) void __tsan_read1_pm(void *);
__attribute__((preserve_most)) void __tsan_read2_pm(void *);
__attribute__((preserve_most)) void __tsan_read4_pm(void *);
__attribute__((preserve_most)) void __tsan_read8_pm(void *);
__attribute__((preserve_most)) void __tsan_write1_pm(void *);
__attribute__((preserve_most)) void __tsan_write2_pm(void *);
__attribute__((preserve_most)) void __tsan_write4_pm(void *);
__attribute__((preserve_most)) void __tsan_write8_pm(void *);
}
typedef void (*Entry)(void *);
__attribute__((preserve_most)) typedef void (*PmEntry)(void *);
static PmEntry const kEntries[2][4] = {
    {__tsan_write1_pm, __tsan_write2_pm, __tsan_write4_pm, __tsan_write8_pm},
    {__tsan_read1_pm, __tsan_read2_pm, __tsan_read4_pm, __tsan_read8_pm}};

// ContainsSameAccess from tsan_rtl_access.cpp, vectorized build (typ as a
// plain access: kAccessNoRodata is never set on these paths).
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

// The same, scalar build.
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

// A few slots and epochs recur, so words of the same thread and epoch as the
// access are common.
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

static u32 RandomWord(FastState fs, u32 cur, uptr addr) {
  switch (Rand() % 12) {
  case 0: return static_cast<u32>(Shadow::kEmpty);
  case 1: return static_cast<u32>(Shadow::kRodata);
  case 2: return cur;                             // the same access
  case 3: return cur ^ (1u << 30);                // the other kind
  case 4: return (cur & ~0xffu) | (Rand() & 0xff); // another byte mask
  case 5: {                                       // another epoch
    FastState o = fs;
    o.SetEpoch(static_cast<Epoch>(Rand() % (1u << kEpochBits)));
    return (Raw(Shadow(o, addr, 1, kAccessWrite)) & ~0x400000ffu) |
           (cur & 0x400000ffu);
  }
  case 6: return cur ^ (static_cast<u32>(1 + Rand() % 255) << 8); // another slot
  case 7: return cur ^ (1u << 31);                // the atomic (ignore) bit
  case 8: return static_cast<u32>(Shadow::FreedMarker());
  case 9:
    return static_cast<u32>(Shadow::FreedInfo(
        static_cast<Sid>(Rand() % 256),
        static_cast<Epoch>(Rand() % (1u << kEpochBits))));
  case 10: {                                      // another thread's access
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
  const uptr shadow_bytes = kGranules * kShadowCnt * kShadowSize;
  if (mmap(shadow_base, shadow_bytes, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) !=
      shadow_base) {
    perror("mmap shadow");
    return 1;
  }
  char *const thr = __tsan_thread_placeholder_local;
  memcpy(thr + 40, &thr, sizeof(thr)); // current: the placeholder itself

  long hits = 0, misses = 0, wrong = 0, ref_disagree = 0, cell_changed = 0;
  long hits_by_kind[2] = {}, misses_by_kind[2] = {};
  for (long i = 0; i < n; i++) {
    const FastState fs = RandomState();
    memcpy(thr, &fs, sizeof(u32));
    const int size_log = Rand() % 4, is_read = Rand() % 2;
    const u32 size = 1u << size_log;
    const uptr addr =
        kBase + (Rand() % kGranules) * 8 + ((Rand() % 8) & ~(size - 1));
    const AccessType typ = is_read ? kAccessRead : kAccessWrite;
    const Shadow cur(fs, addr, size, typ);
    RawShadow *const cell = MemToShadow(addr);
    u32 words[4];
    for (int k = 0; k < 4; k++)
      words[k] = RandomWord(fs, Raw(cur), addr);
    memcpy(cell, words, sizeof(words));

    const bool ref = RefVector(cell, cur, typ);
    if (ref != RefScalar(cell, cur, typ))
      ref_disagree++;
    Miss.called = false;
    kEntries[is_read][size_log](reinterpret_cast<void *>(addr));
    const bool hit = !Miss.called;
    if (memcmp(cell, words, sizeof(words)))
      cell_changed++;
    bool bad = hit != ref;
    if (!hit)
      bad |= Miss.addr != reinterpret_cast<void *>(addr) ||
             Miss.shadow != cell || Miss.cur != Raw(cur) ||
             Miss.id != (is_read ? 0 : 4) + size_log;
    if (bad && wrong++ < 10)
      fprintf(stderr,
              "MISMATCH %s%u addr=%#lx fs=%#x cur=%#x cell=%#x %#x %#x %#x "
              "asm=%s ref=%s handed cell=%p cur=%#x\n",
              is_read ? "read" : "write", size, (unsigned long)addr,
              *reinterpret_cast<u32 *>(thr), Raw(cur), words[0], words[1],
              words[2], words[3], hit ? "hit" : "miss", ref ? "hit" : "miss",
              hit ? nullptr : Miss.shadow, hit ? 0 : Miss.cur);
    (hit ? hits : misses)++;
    (hit ? hits_by_kind : misses_by_kind)[is_read]++;
  }
  fprintf(stderr,
          "cases %ld: hits %ld (write %ld, read %ld), misses %ld (write %ld, "
          "read %ld)\n",
          n, hits, hits_by_kind[0], hits_by_kind[1], misses, misses_by_kind[0],
          misses_by_kind[1]);
  fprintf(stderr, "mismatches %ld, reference variants disagree %ld, cells "
                  "written by the entry %ld\n",
          wrong, ref_disagree, cell_changed);
  return 0;
}

// CHECK-NOT: MISMATCH
// CHECK: cases {{[0-9]+}}: hits {{[1-9][0-9]*}} (write {{[1-9][0-9]*}}, read {{[1-9][0-9]*}}), misses {{[1-9][0-9]*}} (write {{[1-9][0-9]*}}, read {{[1-9][0-9]*}})
// CHECK: mismatches 0, reference variants disagree 0, cells written by the entry 0
