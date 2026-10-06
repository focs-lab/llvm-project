//===-- tsan_interceptors_posix.cpp ---------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file is a part of ThreadSanitizer (TSan), a race detector.
//
//===----------------------------------------------------------------------===//

#define SANITIZER_COMMON_NO_REDEFINE_BUILTINS

#include "tsan_interceptors.h"
#include "tsan_interface.h"

using namespace __tsan;

#include "sanitizer_common/sanitizer_common_interceptors_memintrinsics.inc"

extern "C" {

void *__tsan_memcpy(void *dst, const void *src, uptr size) {
  void *ctx;
#if PLATFORM_HAS_DIFFERENT_MEMCPY_AND_MEMMOVE
  COMMON_INTERCEPTOR_MEMCPY_IMPL(ctx, dst, src, size);
#else
  COMMON_INTERCEPTOR_MEMMOVE_IMPL(ctx, dst, src, size);
#endif
}

void *__tsan_memset(void *dst, int c, uptr size) {
  void *ctx;
  COMMON_INTERCEPTOR_MEMSET_IMPL(ctx, dst, c, size);
}

void *__tsan_memmove(void *dst, const void *src, uptr size) {
  void *ctx;
  COMMON_INTERCEPTOR_MEMMOVE_IMPL(ctx, dst, src, size);
}

// __tsan_memcpy and __tsan_memmove without the source's read range. The
// compiler calls them only under -tsan-memintrin-one-side, when no other
// thread can access the source: a constant global defined in the module, or a
// local whose address is never captured. TSAN_NOSRC_IMPL is
// COMMON_INTERCEPTOR_MEMCPY_IMPL / COMMON_INTERCEPTOR_MEMMOVE_IMPL with the
// READ_RANGE removed, and the entries use it exactly as __tsan_memcpy and
// __tsan_memmove use those (memcpy falls back to memmove's body where the
// platform does not tell them apart). So the destination is checked as stock
// checks it: in the same interceptor scope, with the same caller pc and ignore
// handling; only the top frame of a report names the _nosrc entry.
#define TSAN_NOSRC_IMPL(ctx, func, dst, src, size)          \
  {                                                         \
    if (InterceptorEnabled) {                               \
      if (COMMON_INTERCEPTOR_NOTHING_IS_INITIALIZED)        \
        return internal_memmove(dst, src, size);            \
      COMMON_INTERCEPTOR_ENTER(ctx, func, dst, src, size);  \
      if (common_flags()->intercept_intrin)                 \
        COMMON_INTERCEPTOR_WRITE_RANGE(ctx, dst, size);     \
    }                                                       \
    return REAL(func)(dst, src, size);                      \
  }

void *__tsan_memcpy_nosrc(void *dst, const void *src, uptr size) {
  void *ctx;
#if PLATFORM_HAS_DIFFERENT_MEMCPY_AND_MEMMOVE
  TSAN_NOSRC_IMPL(ctx, memcpy, dst, src, size);
#else
  TSAN_NOSRC_IMPL(ctx, memmove, dst, src, size);
#endif
}

void *__tsan_memmove_nosrc(void *dst, const void *src, uptr size) {
  void *ctx;
  TSAN_NOSRC_IMPL(ctx, memmove, dst, src, size);
}

}  // extern "C"
